#include "engine.hpp"

#include <deque>

namespace chomu_godot {

Engine engine;

namespace {

constexpr size_t kMostParameters = 3;
/// What the engine calls PROPERTY_USAGE_DEFAULT: saved, and in the inspector.
constexpr uint32_t kDefaultUsage = 6;

/// Describes parameters to the engine, for as long as this object lives.
class Properties {
 public:
  explicit Properties(const std::vector<Parameter>& parameters) {
    for (const Parameter& parameter : parameters) {
      list_.push_back({parameter.type, names_.emplace_back(parameter.name).data,
                       names_.emplace_back(parameter.class_name).data, 0, no_hint_.data, kDefaultUsage});
    }
  }
  GDExtensionPropertyInfo* data() { return list_.data(); }

 private:
  String no_hint_{""};
  std::deque<Name> names_;
  std::vector<GDExtensionPropertyInfo> list_;
};

/// Runs a method for a caller that has variants, such as untyped GDScript.
void call_with_variants(void* userdata, GDExtensionClassInstancePtr instance, const GDExtensionConstVariantPtr* variants,
                        GDExtensionInt count, GDExtensionVariantPtr result, GDExtensionCallError* error) {
  const Method& method = *static_cast<const Method*>(userdata);
  size_t most = method.parameters.size(), given = static_cast<size_t>(count);
  if (given > most || given < most - method.optional) {
    error->error = given > most ? GDEXTENSION_CALL_ERROR_TOO_MANY_ARGUMENTS : GDEXTENSION_CALL_ERROR_TOO_FEW_ARGUMENTS;
    error->expected = static_cast<int32_t>(given > most ? most : most - method.optional);
    return;
  }
  for (size_t i = 0; i < given; i++) {
    if (engine.variant_type(variants[i]) == method.parameters[i].type) continue;
    *error = {GDEXTENSION_CALL_ERROR_INVALID_ARGUMENT, static_cast<int32_t>(i), method.parameters[i].type};
    return;
  }

  // All zero bytes are the value of a parameter left out: 0 or an empty string.
  alignas(8) uint8_t values[kMostParameters][16] = {};
  const void* arguments[kMostParameters];
  for (size_t i = 0; i < most; i++) {
    if (i < given) engine.from_variant(method.parameters[i].type)(values[i], const_cast<void*>(variants[i]));
    arguments[i] = values[i];
  }
  Variant answer = method.run(instance, arguments);
  // The engine's `result` is an empty variant, which owns nothing.
  engine.copy_variant(result, answer.data);
  for (size_t i = 0; i < given; i++) {
    if (auto destroy = engine.destructor(method.parameters[i].type)) destroy(values[i]);
  }
}

/// Runs a method for a caller that knows its types. Its `result` is a value
/// of the method's type, which this replaces.
void call_with_types(void* userdata, GDExtensionClassInstancePtr instance, const GDExtensionConstTypePtr* arguments,
                     GDExtensionTypePtr result) {
  const Method& method = *static_cast<const Method*>(userdata);
  Variant answer = method.run(instance, arguments);
  GDExtensionVariantType type = method.result.type;
  if (type == kNothing) return;
  if (type == kObject) {
    // The caller's value holds a reference to the object, which this adds.
    GDExtensionObjectPtr object = nullptr;
    engine.from_variant(kObject)(&object, answer.data);
    engine.set_reference(result, object);
    return;
  }
  if (auto destroy = engine.destructor(type)) destroy(result);
  engine.from_variant(type)(result, answer.data);
}

}  // namespace

PackedBytes::PackedBytes(ByteView bytes) {
  engine.new_bytes(data, nullptr);
  int64_t size = static_cast<int64_t>(bytes.size), error = 0;
  const void* arguments[] = {&size};
  engine.resize_bytes(data, arguments, &error, 1);
  if (size > 0 && error == 0) std::memcpy(engine.byte_at(data, 0), bytes.data, bytes.size);
}

void set(Dictionary& dictionary, const char* key, const Variant& value) {
  GDExtensionVariantPtr place = engine.dictionary_at(dictionary.data, Variant(key).data);
  engine.destroy_variant(place);
  engine.copy_variant(place, value.data);
}

void append(Array& array, const Variant& value) {
  const void* arguments[] = {value.data};
  engine.append(array.data, arguments, nullptr, 1);
}

ByteView view_bytes(GDExtensionConstTypePtr array) {
  int64_t size = 0;
  engine.size_of_bytes(const_cast<void*>(array), nullptr, &size, 0);
  if (size == 0) return {};
  return {engine.const_byte_at(array, 0), static_cast<size_t>(size)};
}

std::string read_string(GDExtensionConstTypePtr string) {
  std::string text(static_cast<size_t>(engine.read_string(string, nullptr, 0)), '\0');
  engine.read_string(string, text.data(), static_cast<GDExtensionInt>(text.size()));
  return text;
}

void add_method(const char* class_name, const Method& method) {
  Name method_name(method.name);
  Properties parameters(method.parameters), result({method.result});
  GDExtensionClassMethodArgumentMetadata metadata[kMostParameters] = {};
  std::deque<Variant> defaults;
  GDExtensionVariantPtr default_pointers[kMostParameters];
  for (size_t i = method.parameters.size() - method.optional; i < method.parameters.size(); i++) {
    size_t at = defaults.size();
    bool text = method.parameters[i].type == kString;
    default_pointers[at] = (text ? defaults.emplace_back("") : defaults.emplace_back(uint64_t{0})).data;
  }
  GDExtensionClassMethodInfo bind{};
  bind.name = method_name.data;
  bind.method_userdata = const_cast<Method*>(&method);
  bind.call_func = call_with_variants;
  bind.ptrcall_func = call_with_types;
  bind.method_flags = GDEXTENSION_METHOD_FLAGS_DEFAULT;
  bind.has_return_value = method.result.type != kNothing;
  bind.return_value_info = result.data();
  bind.argument_count = static_cast<uint32_t>(method.parameters.size());
  bind.arguments_info = parameters.data();
  bind.arguments_metadata = metadata;
  bind.default_argument_count = static_cast<uint32_t>(defaults.size());
  bind.default_arguments = default_pointers;
  engine.add_method(engine.library, Name(class_name).data, &bind);
}

void add_signal(const char* class_name, const Signal& signal) {
  Properties parameters(signal.parameters);
  engine.add_signal(engine.library, Name(class_name).data, Name(signal.name).data, parameters.data(),
                    static_cast<GDExtensionInt>(signal.parameters.size()));
}

void add_property(const char* class_name, const char* name, GDExtensionVariantType type, const char* setter,
                  const char* getter) {
  Properties property({{name, type}});
  engine.add_property(engine.library, Name(class_name).data, property.data(), Name(setter).data, Name(getter).data);
}

bool load(GDExtensionInterfaceGetProcAddress find) {
  bool complete = true;
  auto get = [&](auto& function, const char* name) {
    function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(find(name));
    complete = complete && function;
  };
  get(engine.new_name, "string_name_new_with_latin1_chars");
  get(engine.new_string, "string_new_with_utf8_chars_and_len");
  get(engine.read_string, "string_to_utf8_chars");
  get(engine.byte_at, "packed_byte_array_operator_index");
  get(engine.const_byte_at, "packed_byte_array_operator_index_const");
  get(engine.dictionary_at, "dictionary_operator_index");
  get(engine.variant_type, "variant_get_type");
  get(engine.new_variant, "variant_new_nil");
  get(engine.copy_variant, "variant_new_copy");
  get(engine.destroy_variant, "variant_destroy");
  get(engine.to_variant, "get_variant_from_type_constructor");
  get(engine.from_variant, "get_variant_to_type_constructor");
  get(engine.destructor, "variant_get_ptr_destructor");
  get(engine.new_object, "classdb_construct_object");
  get(engine.set_instance, "object_set_instance");
  get(engine.set_reference, "ref_set_object");
  get(engine.call, "object_method_bind_call");
  get(engine.call_with_types, "object_method_bind_ptrcall");
  get(engine.add_class, "classdb_register_extension_class3");
  get(engine.add_method, "classdb_register_extension_class_method");
  get(engine.add_signal, "classdb_register_extension_class_signal");
  get(engine.add_property, "classdb_register_extension_class_property");
  get(engine.remove_class, "classdb_unregister_extension_class");
  GDExtensionInterfaceVariantGetPtrConstructor constructor;
  GDExtensionInterfaceVariantGetPtrBuiltinMethod builtin;
  get(constructor, "variant_get_ptr_constructor");
  get(builtin, "variant_get_ptr_builtin_method");
  get(engine.method, "classdb_get_method_bind");
  if (!complete) return false;
  // Each 0 is the constructor without arguments, and 2 is Signal(object, name).
  engine.new_bytes = constructor(kBytes, 0);
  engine.new_dictionary = constructor(kDictionary, 0);
  engine.new_array = constructor(kArray, 0);
  engine.new_signal = constructor(kSignal, 2);
  // The numbers are the methods' hashes in extension_api.json.
  engine.size_of_bytes = builtin(kBytes, Name("size").data, 3173160232);
  engine.resize_bytes = builtin(kBytes, Name("resize").data, 848867239);
  engine.append = builtin(kArray, Name("append").data, 3316032543);
  engine.emit_signal = engine.method(Name("Object").data, Name("emit_signal").data, 4047867050);
  return engine.new_bytes && engine.new_dictionary && engine.new_array && engine.new_signal && engine.size_of_bytes &&
         engine.resize_bytes && engine.append && engine.emit_signal;
}

}  // namespace chomu_godot
