// What the add-on shares to talk to the engine: its functions, its value
// types, and how a class tells the engine about its methods and signals. It
// uses the C interface that the engine writes out itself, so it needs no
// godot-cpp.
#pragma once

#include <gdextension_interface.h>

#include <cstring>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "../src/bytes.hpp"

namespace chomu_godot {

using chomu::ByteView;

constexpr auto kNothing = GDEXTENSION_VARIANT_TYPE_NIL;
constexpr auto kBool = GDEXTENSION_VARIANT_TYPE_BOOL;
constexpr auto kInt = GDEXTENSION_VARIANT_TYPE_INT;
constexpr auto kString = GDEXTENSION_VARIANT_TYPE_STRING;
constexpr auto kName = GDEXTENSION_VARIANT_TYPE_STRING_NAME;
constexpr auto kObject = GDEXTENSION_VARIANT_TYPE_OBJECT;
constexpr auto kSignal = GDEXTENSION_VARIANT_TYPE_SIGNAL;
constexpr auto kDictionary = GDEXTENSION_VARIANT_TYPE_DICTIONARY;
constexpr auto kArray = GDEXTENSION_VARIANT_TYPE_ARRAY;
constexpr auto kBytes = GDEXTENSION_VARIANT_TYPE_PACKED_BYTE_ARRAY;

/// The engine's functions, from `load`.
struct Engine {
  GDExtensionClassLibraryPtr library;
  GDExtensionInterfaceStringNameNewWithLatin1Chars new_name;
  GDExtensionInterfaceStringNewWithUtf8CharsAndLen new_string;
  GDExtensionInterfaceStringToUtf8Chars read_string;
  GDExtensionInterfacePackedByteArrayOperatorIndex byte_at;
  GDExtensionInterfacePackedByteArrayOperatorIndexConst const_byte_at;
  GDExtensionInterfaceDictionaryOperatorIndex dictionary_at;
  GDExtensionInterfaceVariantGetType variant_type;
  GDExtensionInterfaceVariantNewNil new_variant;
  GDExtensionInterfaceVariantNewCopy copy_variant;
  GDExtensionInterfaceVariantDestroy destroy_variant;
  GDExtensionInterfaceGetVariantFromTypeConstructor to_variant;
  GDExtensionInterfaceGetVariantToTypeConstructor from_variant;
  GDExtensionInterfaceVariantGetPtrDestructor destructor;
  GDExtensionInterfaceClassdbConstructObject new_object;
  GDExtensionInterfaceObjectSetInstance set_instance;
  GDExtensionInterfaceRefSetObject set_reference;
  GDExtensionInterfaceObjectMethodBindCall call;
  GDExtensionInterfaceObjectMethodBindPtrcall call_with_types;
  GDExtensionInterfaceClassdbRegisterExtensionClass3 add_class;
  GDExtensionInterfaceClassdbRegisterExtensionClassMethod add_method;
  GDExtensionInterfaceClassdbRegisterExtensionClassSignal add_signal;
  GDExtensionInterfaceClassdbRegisterExtensionClassProperty add_property;
  GDExtensionInterfaceClassdbUnregisterExtensionClass remove_class;
  GDExtensionPtrConstructor new_bytes, new_dictionary, new_array, new_signal;
  GDExtensionPtrBuiltInMethod size_of_bytes, resize_bytes, append;
  GDExtensionInterfaceClassdbGetMethodBind method;
  GDExtensionMethodBindPtr emit_signal;
};
extern Engine engine;

/// Finds the engine's functions. False if the engine is too old.
bool load(GDExtensionInterfaceGetProcAddress find);

/// An engine value. The engine moves these types as plain bytes, and says in
/// extension_api.json how many each one has.
template <GDExtensionVariantType Type, size_t Size>
struct Value {
  Value() = default;
  Value(const Value&) = delete;
  Value& operator=(const Value&) = delete;
  ~Value() { engine.destructor(Type)(data); }

  alignas(8) uint8_t data[Size];
};

struct Name : Value<kName, 8> {
  explicit Name(const char* text) { engine.new_name(data, text, false); }
};

struct String : Value<kString, 8> {
  explicit String(std::string_view text) {
    engine.new_string(data, text.data(), static_cast<GDExtensionInt>(text.size()));
  }
};

struct PackedBytes : Value<kBytes, 16> {
  explicit PackedBytes(ByteView bytes);
};

struct Dictionary : Value<kDictionary, 8> {
  Dictionary() { engine.new_dictionary(data, nullptr); }
};

struct Array : Value<kArray, 8> {
  Array() { engine.new_array(data, nullptr); }
};

struct Variant {
  Variant() { engine.new_variant(data); }
  Variant(bool value) {
    GDExtensionBool flag = value;
    engine.to_variant(kBool)(data, &flag);
  }
  // A player id is a u64, and the engine's integers are signed. The id keeps
  // its 64 bits, so ids stay distinct and compare equal.
  Variant(uint64_t value) : Variant(kInt, &value) {}
  Variant(const Name& name) : Variant(kName, name.data) {}
  Variant(std::string_view text) : Variant(kString, String(text).data) {}
  Variant(const std::string& text) : Variant(std::string_view(text)) {}
  Variant(const char* text) : Variant(std::string_view(text)) {}
  Variant(ByteView bytes) : Variant(kBytes, PackedBytes(bytes).data) {}
  Variant(const Dictionary& dictionary) : Variant(kDictionary, dictionary.data) {}
  Variant(const Array& array) : Variant(kArray, array.data) {}
  /// Holds the object, if the engine counts its references.
  Variant(GDExtensionObjectPtr object) : Variant(kObject, &object) {}
  Variant(GDExtensionVariantType type, const void* value) { engine.to_variant(type)(data, const_cast<void*>(value)); }
  Variant(const Variant& other) { engine.copy_variant(data, other.data); }
  Variant& operator=(const Variant&) = delete;
  ~Variant() { engine.destroy_variant(data); }

  alignas(8) uint8_t data[24];
};

/// Sets `dictionary[key]`.
void set(Dictionary& dictionary, const char* key, const Variant& value);
void append(Array& array, const Variant& value);

ByteView view_bytes(GDExtensionConstTypePtr array);
std::string read_string(GDExtensionConstTypePtr string);
inline int64_t read_int(GDExtensionConstTypePtr value) { return *static_cast<const int64_t*>(value); }

/// Emits a signal of `object`. The handlers run before this returns.
template <typename... Arguments>
void emit(GDExtensionObjectPtr object, const char* signal, const Arguments&... arguments) {
  const Variant values[] = {Name(signal), arguments...};
  const void* pointers[std::size(values)];
  for (size_t i = 0; i < std::size(values); i++) pointers[i] = values[i].data;
  Variant result;
  GDExtensionCallError error{};
  engine.call(engine.emit_signal, object, pointers, std::size(values), result.data, &error);
}

struct Parameter {
  const char* name;
  GDExtensionVariantType type;
  /// For an object: its class.
  const char* class_name = "";
};

struct Method {
  const char* name;
  std::vector<Parameter> parameters;
  /// How many of the last parameters a caller may leave out. One left out is
  /// 0 or an empty string.
  size_t optional;
  /// The type is `kNothing` for a method that returns nothing.
  Parameter result;
  /// `instance` is the object that the class made for the engine's object.
  /// A method that returns nothing gives an empty variant.
  Variant (*run)(void* instance, const GDExtensionConstTypePtr* arguments);
};

struct Signal {
  const char* name;
  std::vector<Parameter> parameters;
};

/// Tell the engine about a member of a class. A method must last as long as
/// the class.
void add_method(const char* class_name, const Method& method);
void add_signal(const char* class_name, const Signal& signal);
/// A property that the inspector shows and a scene saves. The class has the
/// two methods already.
void add_property(const char* class_name, const char* name, GDExtensionVariantType type, const char* setter,
                  const char* getter);

}  // namespace chomu_godot
