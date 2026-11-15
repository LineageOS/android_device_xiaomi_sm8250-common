/*
 * Copyright (C) 2026 Flicker372 <flicker372@outlook.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "qmi_abi.h"

#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
#include <sys/system_properties.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The audited QMI ABI requires a little-endian target"
#endif

namespace qmi_compat {
namespace {

// Values from the public QMI IDL API, also used by the original vendor codec.
constexpr int32_t kSuccess = 0;
constexpr int32_t kBufferTooSmall = -41;
constexpr int32_t kArrayTooBig = -42;
constexpr int32_t kMessageNotFound = -43;
constexpr int32_t kDuplicateTlv = -44;
constexpr int32_t kInconsistentLength = -45;
constexpr int32_t kMissingTlv = -46;
constexpr int32_t kParameterError = -47;
constexpr int32_t kUnsupportedService = -48;
constexpr int32_t kUnknownMandatoryTlv = -49;

constexpr uint32_t kXiaomiService = 0xffe4;
constexpr uint16_t kSyncMessage = 2;
constexpr uint16_t kEventMessage = 3;
constexpr uint32_t kCommonOperation = 2;
constexpr size_t kModernArraySize = 550;
constexpr size_t kLegacyArraySize = 512;
constexpr size_t kModernWireSize = 567;
constexpr size_t kLegacyWireSize = 529;
constexpr size_t kPayloadOffset = 9;
constexpr size_t kPathOffset = 5;
constexpr size_t kBlockCapacity = 424;
constexpr uint32_t kCommonResponseSize = 444;
constexpr uint32_t kCommonResponseHeader = 20;
constexpr char kDeviceProperty[] = "ro.vendor.radio.midevice";
constexpr char kCodecPath[] = "/vendor/lib64/libqmi_encdec.so";
constexpr char kLogTag[] = "QmiCompat";

struct Message {
    uint32_t code;
    uint32_t length;
    uint8_t payload_valid;
    uint8_t payload[kModernArraySize];
};

static_assert(sizeof(Message) == 560);
static_assert(offsetof(Message, payload) == kPayloadOffset);
static_assert(kModernWireSize - kLegacyWireSize == kModernArraySize - kLegacyArraySize);

struct CommonLayout {
    uint32_t size;
    size_t path_capacity;
    size_t metadata_offset;
    size_t block_offset;
};

constexpr CommonLayout kModernLayout = {544, 100, 108, 120};
constexpr CommonLayout kLegacyLayout = {512, 71, 76, 88};
static_assert(kModernLayout.size - kModernLayout.block_offset == kBlockCapacity);
static_assert(kLegacyLayout.size - kLegacyLayout.block_offset == kBlockCapacity);

enum class CommonOperation : uint8_t {
    NvRead = 1,
    NvWrite = 2,
    NvDelete = 3,
    EfsRead = 4,
    EfsWrite = 5,
    EfsDelete = 6,
    EfsCompare = 7,
    EfsCopy = 8,
    EfsStat = 9,
    EfsExists = 10,
};

enum class DeviceMode { Native, Legacy, Unavailable };
enum class Schema { Other, Modern, Legacy, Unsupported };

struct Codec {
    void* handle = nullptr;
    EncodeFunction encode = nullptr;
    DecodeFunction decode = nullptr;
};

Codec gCodec;
pthread_once_t gCodecOnce = PTHREAD_ONCE_INIT;

uint16_t Read16(const uint8_t* source) {
    return static_cast<uint16_t>(source[0] | (static_cast<uint16_t>(source[1]) << 8));
}

uint32_t Read32(const uint8_t* source) {
    uint32_t value;
    memcpy(&value, source, sizeof(value));
    return value;
}

void Write16(uint8_t* destination, uint16_t value) {
    destination[0] = static_cast<uint8_t>(value);
    destination[1] = static_cast<uint8_t>(value >> 8);
}

void Write32(uint8_t* destination, uint32_t value) {
    memcpy(destination, &value, sizeof(value));
}

void LoadCodec() {
    gCodec.handle = dlopen(kCodecPath, RTLD_NOW | RTLD_LOCAL);
    if (gCodec.handle != nullptr) {
        gCodec.encode =
                reinterpret_cast<EncodeFunction>(dlsym(gCodec.handle, "qmi_idl_message_encode"));
        gCodec.decode =
                reinterpret_cast<DecodeFunction>(dlsym(gCodec.handle, "qmi_idl_message_decode"));
    }
    if (gCodec.encode == nullptr || gCodec.decode == nullptr ||
        gCodec.encode == &qmi_idl_message_encode || gCodec.decode == &qmi_idl_message_decode) {
        // Keep initialization failure permanent; never recurse through our own symbols.
        gCodec.encode = nullptr;
        gCodec.decode = nullptr;
        if (gCodec.handle != nullptr) {
            dlclose(gCodec.handle);
            gCodec.handle = nullptr;
        }
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "Cannot resolve original vendor codec");
    }
}

bool CodecReady() {
    return pthread_once(&gCodecOnce, LoadCodec) == 0 && gCodec.encode != nullptr &&
           gCodec.decode != nullptr;
}

DeviceMode GetDeviceMode() {
    static DeviceMode deviceMode = DeviceMode::Unavailable;
    char device[PROP_VALUE_MAX] = {};

    if (deviceMode != DeviceMode::Unavailable) {
        return deviceMode;
    }

    // Do not cache an absent property during early startup. ro.* values are immutable
    // once published, and no Android-version or QMI-version probing is performed.
    if (__system_property_get(kDeviceProperty, device) <= 0) {
        return DeviceMode::Unavailable;
    }

    deviceMode = (!strcmp(device, "munch") || !strcmp(device, "pipa"))
            ? DeviceMode::Native
            : DeviceMode::Legacy;

    return deviceMode;
}

bool MatchesSchema(const ServiceObject* service, bool modern) {
    const uint32_t array_size = modern ? kModernArraySize : kLegacyArraySize;
    const uint32_t wire_size = modern ? kModernWireSize : kLegacyWireSize;
    const uint32_t struct_size = modern ? sizeof(Message) : 524;
    const uint8_t descriptor[] = {0x01,
                                  0x02,
                                  0x00,
                                  0x02,
                                  0x02,
                                  0x04,
                                  0xc1,
                                  0x10,
                                  0x60,
                                  0x09,
                                  static_cast<uint8_t>(array_size),
                                  static_cast<uint8_t>(array_size >> 8)};
    if (service->library_version != 6 || service->major_version != 1 ||
        service->minor_version != 1 || service->maximum_length != wire_size ||
        service->parent != nullptr || service->message_counts[0] != 2 ||
        service->message_counts[1] != 2 || service->message_counts[2] != 1) {
        return false;
    }
    const TypeTable* table = service->type_table;
    if (table == nullptr || table->type_count != 0 || table->message_count != 5 ||
        table->reference_count != 1 || table->types != nullptr || table->messages == nullptr ||
        table->references == nullptr || table->references[0] != table || table->ranges != nullptr) {
        return false;
    }
    for (size_t index = 0; index < 5; ++index) {
        const MessageTableEntry& entry = table->messages[index];
        if (entry.c_struct_size != struct_size || entry.descriptor == nullptr ||
            memcmp(entry.descriptor, descriptor, sizeof(descriptor)) != 0) {
            return false;
        }
    }
    constexpr uint16_t kTypeIndices[3][2] = {{0, 2}, {1, 3}, {4, 0}};
    for (size_t kind = 0; kind < 3; ++kind) {
        if (service->message_tables[kind] == nullptr) {
            return false;
        }
        for (size_t index = 0; index < service->message_counts[kind]; ++index) {
            const ServiceMessageEntry& entry = service->message_tables[kind][index];
            const uint16_t expected_id =
                    kind == 2 ? kEventMessage : static_cast<uint16_t>(kSyncMessage + index);
            if (entry.message_id != expected_id || entry.type_index != kTypeIndices[kind][index] ||
                entry.maximum_length != wire_size) {
                return false;
            }
        }
    }
    return true;
}

Schema GetSchema(const ServiceObject* service) {
    if (service == nullptr || service->service_id != kXiaomiService) {
        return Schema::Other;
    }
    if (MatchesSchema(service, true)) {
        return Schema::Modern;
    }
    if (MatchesSchema(service, false)) {
        return Schema::Legacy;
    }
    return Schema::Unsupported;
}

bool IsKnownMessage(MessageType type, uint16_t message_id) {
    switch (type) {
        case MessageType::Request:
        case MessageType::Response:
            return message_id == kSyncMessage || message_id == kEventMessage;
        case MessageType::Indication:
            return message_id == kEventMessage;
    }
    return false;
}

int32_t CheckExplicitPath(uint8_t length, size_t limit) {
    if (length == 0) {
        return kParameterError;
    }
    return length <= limit ? kSuccess : kArrayTooBig;
}

int32_t ConvertCommonRequest(const uint8_t* source, const CommonLayout& source_layout,
                             uint8_t* destination, const CommonLayout& destination_layout) {
    const auto operation = static_cast<CommonOperation>(source[0]);
    size_t path_length = 0;
    uint32_t block_length = 0;
    int32_t error = kSuccess;
    const uint32_t first = Read32(source + source_layout.metadata_offset);
    const uint32_t second = Read32(source + source_layout.metadata_offset + 4);
    const uint32_t offset = Read32(source + source_layout.metadata_offset + 8);
    switch (operation) {
        case CommonOperation::NvRead:
        case CommonOperation::NvDelete:
            break;
        case CommonOperation::NvWrite:
            block_length = first;
            if (block_length == 0) {
                return kParameterError;
            }
            break;
        case CommonOperation::EfsRead:
            path_length = source[4];
            error = CheckExplicitPath(source[4], 71);
            break;
        case CommonOperation::EfsWrite:
            path_length = source[4];
            error = CheckExplicitPath(source[4], 70);
            block_length = second;
            if (first == 0 || block_length == 0 || offset > first ||
                block_length > first - offset) {
                return kInconsistentLength;
            }
            break;
        case CommonOperation::EfsCompare:
        case CommonOperation::EfsCopy:
            path_length = source[4];
            error = CheckExplicitPath(source[4], 70);
            block_length = first;
            if (block_length == 0) {
                return kParameterError;
            }
            if (block_length > 70) {
                return kArrayTooBig;
            }
            break;
        case CommonOperation::EfsDelete:
        case CommonOperation::EfsExists:
            path_length = source[4];
            error = CheckExplicitPath(source[4], 70);
            break;
        case CommonOperation::EfsStat:
            // stat uses a terminated string, not the explicit path-length byte.
            path_length = strnlen(reinterpret_cast<const char*>(source + kPathOffset),
                                  source_layout.path_capacity);
            if (path_length == 0) {
                return kParameterError;
            }
            if (path_length > 70) {
                return kArrayTooBig;
            }
            break;
        default:
            return kMessageNotFound;
    }
    if (error != kSuccess) {
        return error;
    }
    if (block_length > kBlockCapacity) {
        return kArrayTooBig;
    }
    memset(destination, 0, destination_layout.size);
    memcpy(destination, source, kPathOffset);
    memcpy(destination + kPathOffset, source + kPathOffset, path_length);
    // All three metadata words move together: NV length / EFS total, block length,
    // and file offset. Their values and the 424-byte chunk capacity do not change.
    memcpy(destination + destination_layout.metadata_offset, source + source_layout.metadata_offset,
           3 * sizeof(uint32_t));
    memcpy(destination + destination_layout.block_offset, source + source_layout.block_offset,
           block_length);
    return kSuccess;
}

int32_t PrepareForEncode(Message* message, MessageType type, uint16_t message_id) {
    if (message->payload_valid > 1) {
        return kParameterError;
    }
    if (type == MessageType::Request && message_id == kSyncMessage &&
        message->code == kCommonOperation && message->payload_valid != 0) {
        uint8_t converted[kLegacyLayout.size] = {};
        const CommonLayout* source_layout;
        if (message->length == kModernLayout.size) {
            source_layout = &kModernLayout;
        } else if (message->length == kLegacyLayout.size) {
            // An already legacy common request must not have its offsets moved twice.
            source_layout = &kLegacyLayout;
        } else {
            return kInconsistentLength;
        }
        const int32_t error =
                ConvertCommonRequest(message->payload, *source_layout, converted, kLegacyLayout);
        if (error != kSuccess) {
            return error;
        }
        memset(message->payload, 0, sizeof(message->payload));
        memcpy(message->payload, converted, sizeof(converted));
        message->length = kLegacyLayout.size;
    }
    if (message->length > kLegacyArraySize) {
        return kArrayTooBig;
    }
    if (message->payload_valid == 0 && message->length != 0 &&
        !(type == MessageType::Response && message->code != 0)) {
        return kInconsistentLength;
    }
    const size_t used = message->payload_valid != 0 ? message->length : 0;
    memset(message->payload + used, 0, sizeof(message->payload) - used);
    return kSuccess;
}

struct WireMessage {
    const uint8_t* code = nullptr;
    const uint8_t* length = nullptr;
    const uint8_t* payload = nullptr;
    bool standard_error = false;
};

int32_t ParseWire(const void* source, uint32_t source_length, size_t array_size, MessageType type,
                  WireMessage* message) {
    if (source == nullptr && source_length != 0) {
        return kParameterError;
    }
    // A QMI body length is 16-bit, including optional fields unknown to this schema.
    if (source_length > UINT16_MAX) {
        return kArrayTooBig;
    }
    const auto* bytes = static_cast<const uint8_t*>(source);
    size_t remaining = source_length;
    while (remaining != 0) {
        if (remaining < 3) {
            return kInconsistentLength;
        }
        const uint8_t tag = bytes[0];
        const size_t length = Read16(bytes + 1);
        bytes += 3;
        remaining -= 3;
        if (length > remaining) {
            return kInconsistentLength;
        }
        const uint8_t** field = nullptr;
        size_t expected_length = 0;
        switch (tag) {
            case 0x01:
                field = &message->code;
                expected_length = 4;
                break;
            case 0x02:
                field = &message->length;
                expected_length = 4;
                break;
            case 0x10:
                field = &message->payload;
                expected_length = array_size;
                break;
            default:
                if (tag < 0x10) {
                    return kUnknownMandatoryTlv;
                }
                // Qualcomm's decoder ignores unknown optional TLVs, including repeats.
                break;
        }
        if (field != nullptr) {
            if (*field != nullptr) {
                return kDuplicateTlv;
            }
            if (length != expected_length) {
                return kInconsistentLength;
            }
            *field = bytes;
        }
        bytes += length;
        remaining -= length;
    }
    if (type == MessageType::Response && message->code == nullptr && message->length != nullptr &&
        message->payload == nullptr && Read16(message->length) == 1) {
        // Infrastructure error-only responses have result/error uint16 fields,
        // whereas Xiaomi's normal TLV 0x02 is a uint32 payload length.
        message->standard_error = true;
        return kSuccess;
    }
    if (message->code == nullptr || message->length == nullptr) {
        return kMissingTlv;
    }
    const uint32_t length = Read32(message->length);
    if (length > kLegacyArraySize) {
        return kArrayTooBig;
    }
    if (message->payload == nullptr && length != 0 &&
        !(type == MessageType::Response && Read32(message->code) != 0)) {
        return kInconsistentLength;
    }
    return kSuccess;
}

int32_t BuildWire(const WireMessage& message, size_t array_size, uint8_t* destination,
                  size_t destination_capacity, uint32_t* written) {
    const size_t size =
            message.standard_error ? 7 : 14 + (message.payload != nullptr ? 3 + array_size : 0);
    if (size > destination_capacity) {
        return kBufferTooSmall;
    }
    if (message.standard_error) {
        destination[0] = 0x02;
        Write16(destination + 1, 4);
        memcpy(destination + 3, message.length, 4);
    } else {
        destination[0] = 0x01;
        Write16(destination + 1, 4);
        memcpy(destination + 3, message.code, 4);
        destination[7] = 0x02;
        Write16(destination + 8, 4);
        memcpy(destination + 10, message.length, 4);
        if (message.payload != nullptr) {
            destination[14] = 0x10;
            Write16(destination + 15, static_cast<uint16_t>(array_size));
            // Both directions retain precisely the legacy array. Padding belongs to
            // the IDL array only; it never moves or extends an inner response packet.
            memcpy(destination + 17, message.payload, kLegacyArraySize);
            if (array_size > kLegacyArraySize) {
                memset(destination + 17 + kLegacyArraySize, 0, array_size - kLegacyArraySize);
            }
        }
    }
    *written = static_cast<uint32_t>(size);
    return kSuccess;
}

int32_t FinishDecode(Message* message, const WireMessage& wire, MessageType type,
                     uint16_t message_id) {
    if (wire.standard_error) {
        // The original v6 decoder suppresses missing mandatory TLVs on an error, but
        // would leave Xiaomi's result word zero. Make the packed result/error visible
        // to the original wrapper and prevent any successful empty-response handling.
        message->code = Read32(wire.length);
        message->length = 0;
        message->payload_valid = 0;
        memset(message->payload, 0, sizeof(message->payload));
        return kSuccess;
    }
    if (type == MessageType::Request && message_id == kSyncMessage &&
        message->code == kCommonOperation && message->payload_valid != 0) {
        if (message->length != kLegacyLayout.size) {
            return kInconsistentLength;
        }
        uint8_t converted[kModernLayout.size] = {};
        const int32_t error =
                ConvertCommonRequest(message->payload, kLegacyLayout, converted, kModernLayout);
        if (error != kSuccess) {
            return error;
        }
        memset(message->payload, 0, sizeof(message->payload));
        memcpy(message->payload, converted, sizeof(converted));
        message->length = kModernLayout.size;
    }
    if (type == MessageType::Response && message_id == kSyncMessage && message->code == 0 &&
        message->payload_valid != 0 && message->length == kCommonResponseSize) {
        const uint32_t operation = Read32(message->payload);
        if (operation >= static_cast<uint8_t>(CommonOperation::NvRead) &&
            operation <= static_cast<uint8_t>(CommonOperation::EfsExists)) {
            const uint32_t total = Read32(message->payload + 4);
            const uint32_t chunk = Read32(message->payload + 8);
            const uint32_t offset = Read32(message->payload + 12);
            const uint32_t status = Read32(message->payload + 16);
            if (chunk > kBlockCapacity || chunk > message->length - kCommonResponseHeader) {
                return kInconsistentLength;
            }
            if (status == 0 && (chunk > total || offset > UINT32_MAX - chunk)) {
                return kInconsistentLength;
            }
        }
    }
    return kSuccess;
}

void InvalidateOutput(void* destination, uint32_t capacity) {
    if (destination == nullptr) {
        return;
    }
    const size_t size = capacity < sizeof(Message) ? capacity : sizeof(Message);
    memset(destination, 0, size);
    if (size >= sizeof(uint32_t)) {
        // xiaomi_extend_qmi_ind_cb ignores decode's return value and dispatches
        // event IDs 0..6. UINT32_MAX also fails the synchronous result check.
        Write32(static_cast<uint8_t*>(destination), UINT32_MAX);
    }
}

}  // namespace
}  // namespace qmi_compat

extern "C" int32_t qmi_idl_message_encode(const qmi_compat::ServiceObject* service,
                                          qmi_compat::MessageType type, uint16_t message_id,
                                          const void* source, uint32_t source_length,
                                          void* destination, uint32_t destination_length,
                                          uint32_t* encoded_length) {
    using namespace qmi_compat;
    if (!CodecReady()) {
        if (encoded_length != nullptr) {
            *encoded_length = 0;
        }
        return kParameterError;
    }
    const DeviceMode mode = GetDeviceMode();
    if (mode == DeviceMode::Native) {
        return gCodec.encode(service, type, message_id, source, source_length, destination,
                             destination_length, encoded_length);
    }
    const Schema schema = GetSchema(service);
    if (schema == Schema::Other || schema == Schema::Legacy) {
        return gCodec.encode(service, type, message_id, source, source_length, destination,
                             destination_length, encoded_length);
    }
    if (encoded_length != nullptr) {
        *encoded_length = 0;
    }
    if (schema == Schema::Unsupported) {
        return kUnsupportedService;
    }
    if (mode == DeviceMode::Unavailable || source == nullptr || destination == nullptr ||
        encoded_length == nullptr) {
        return kParameterError;
    }
    if (!IsKnownMessage(type, message_id)) {
        return kMessageNotFound;
    }
    if (source_length < sizeof(Message)) {
        return kBufferTooSmall;
    }
    Message message = {};
    memcpy(&message, source, sizeof(message));
    int32_t error = PrepareForEncode(&message, type, message_id);
    if (error != kSuccess) {
        return error;
    }
    uint8_t modern[kModernWireSize] = {};
    uint32_t modern_length = 0;
    error = gCodec.encode(service, type, message_id, &message, sizeof(message), modern,
                          sizeof(modern), &modern_length);
    if (error != kSuccess) {
        return error;
    }
    WireMessage wire;
    error = ParseWire(modern, modern_length, kModernArraySize, type, &wire);
    if (error != kSuccess) {
        return error;
    }
    return BuildWire(wire, kLegacyArraySize, static_cast<uint8_t*>(destination), destination_length,
                     encoded_length);
}

extern "C" int32_t qmi_idl_message_decode(const qmi_compat::ServiceObject* service,
                                          qmi_compat::MessageType type, uint16_t message_id,
                                          const void* source, uint32_t source_length,
                                          void* destination, uint32_t destination_length) {
    using namespace qmi_compat;
    if (!CodecReady()) {
        if (service != nullptr && service->service_id == kXiaomiService) {
            InvalidateOutput(destination, destination_length);
        }
        return kParameterError;
    }
    const DeviceMode mode = GetDeviceMode();
    if (mode == DeviceMode::Native) {
        return gCodec.decode(service, type, message_id, source, source_length, destination,
                             destination_length);
    }
    const Schema schema = GetSchema(service);
    if (schema == Schema::Other || schema == Schema::Legacy) {
        return gCodec.decode(service, type, message_id, source, source_length, destination,
                             destination_length);
    }
    // Decode into a local C-struct and publish only on success. Set the caller's
    // output to a non-dispatchable failure state before parsing or calling the codec.
    InvalidateOutput(destination, destination_length);
    if (schema == Schema::Unsupported) {
        return kUnsupportedService;
    }
    if (mode == DeviceMode::Unavailable || destination == nullptr) {
        return kParameterError;
    }
    if (!IsKnownMessage(type, message_id)) {
        return kMessageNotFound;
    }
    if (destination_length < sizeof(Message)) {
        return kBufferTooSmall;
    }
    WireMessage wire;
    int32_t error = ParseWire(source, source_length, kLegacyArraySize, type, &wire);
    if (error != kSuccess) {
        return error;
    }
    uint8_t modern[kModernWireSize] = {};
    uint32_t modern_length = 0;
    error = BuildWire(wire, kModernArraySize, modern, sizeof(modern), &modern_length);
    if (error != kSuccess) {
        return error;
    }
    Message message = {};
    error = gCodec.decode(service, type, message_id, modern, modern_length, &message,
                          sizeof(message));
    if (error != kSuccess) {
        return error;
    }
    error = FinishDecode(&message, wire, type, message_id);
    if (error != kSuccess) {
        return error;
    }
    memcpy(destination, &message, sizeof(message));
    return kSuccess;
}
