/*
 * Copyright (C) 2026 Flicker372 <flicker372@outlook.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

// Minimal, independently maintained declarations of the QMI IDL v6 arm64 ABI.
// The shim does not redistribute or link Qualcomm's codec implementation.
namespace qmi_compat {

enum class MessageType : int32_t { Request = 0, Response = 1, Indication = 2 };

struct MessageTableEntry {
    uint32_t c_struct_size;
    const uint8_t* descriptor;
};

struct ServiceMessageEntry {
    uint16_t message_id;
    uint16_t type_index;
    uint16_t maximum_length;
};

struct TypeTable {
    uint16_t type_count;
    uint16_t message_count;
    uint8_t reference_count;
    const void* types;
    const MessageTableEntry* messages;
    const TypeTable* const* references;
    const void* ranges;
};

struct ServiceObject {
    uint32_t library_version;
    uint32_t major_version;
    uint32_t service_id;
    uint32_t maximum_length;
    uint16_t message_counts[3];
    const ServiceMessageEntry* message_tables[3];
    const TypeTable* type_table;
    uint32_t minor_version;
    const ServiceObject* parent;
};

static_assert(sizeof(void*) == 8, "Only the audited arm64 QMI ABI is supported");
static_assert(sizeof(MessageType) == 4);
static_assert(sizeof(MessageTableEntry) == 16);
static_assert(sizeof(ServiceMessageEntry) == 6);
static_assert(sizeof(TypeTable) == 40);
static_assert(offsetof(TypeTable, messages) == 16);
static_assert(offsetof(TypeTable, references) == 24);
static_assert(sizeof(ServiceObject) == 72);
static_assert(offsetof(ServiceObject, message_tables) == 24);
static_assert(offsetof(ServiceObject, type_table) == 48);
static_assert(offsetof(ServiceObject, parent) == 64);

using EncodeFunction = int32_t (*)(const ServiceObject*, MessageType, uint16_t, const void*,
                                   uint32_t, void*, uint32_t, uint32_t*);
using DecodeFunction = int32_t (*)(const ServiceObject*, MessageType, uint16_t, const void*,
                                   uint32_t, void*, uint32_t);

}  // namespace qmi_compat

extern "C" {

__attribute__((visibility("default"))) int32_t
qmi_idl_message_encode(const qmi_compat::ServiceObject* service, qmi_compat::MessageType type,
                       uint16_t message_id, const void* source, uint32_t source_length,
                       void* destination, uint32_t destination_length, uint32_t* encoded_length);

__attribute__((visibility("default"))) int32_t qmi_idl_message_decode(
        const qmi_compat::ServiceObject* service, qmi_compat::MessageType type, uint16_t message_id,
        const void* source, uint32_t source_length, void* destination, uint32_t destination_length);

}  // extern "C"
