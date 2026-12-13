#!/usr/bin/env -S PYTHONPATH=../../../tools/extract-utils python3
#
# SPDX-FileCopyrightText: 2024 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

from extract_utils.bp_builder import BpBuilder
from extract_utils.bp_encoder import BpJSONEncoder
from extract_utils.elf import (
    get_file_machine_bits_libs,
    remove_libs_so_ending,
)
from extract_utils.main import (
    ExtractUtils,
    ExtractUtilsModule,
)
from extract_utils.fixups_blob import (
    blob_fixup,
    blob_fixups_user_type,
)
from extract_utils.fixups_lib import (
    lib_fixups,
    lib_fixups_user_type,
    run_libs_fixup,
)

blob_fixups: blob_fixups_user_type = {
    'system/framework/WfdCommon.jar': blob_fixup()
        .apktool_patch('blob-patches/WfdCommon.patch'),
    'system_ext/lib64/libwfdservice.so': blob_fixup()
        .replace_needed('android.media.audio.common.types-V4-cpp.so', 'android.media.audio.common.types-V5-cpp.so'),
    'vendor/etc/init/init.mi_thermald.rc': blob_fixup()
        .regex_replace('.*seclabel u:r:mi_thermald:s0\n', ''),
    'vendor/etc/seccomp_policy/atfwd@2.0.policy': blob_fixup()
        .add_line_if_missing('gettid: 1'),
    (
        'vendor/lib64/libril-qc-hal-qmi-default.so',
        'vendor/lib64/libril-qc-hal-qmi-legacy.so',
    ): blob_fixup()
        .binary_regex_replace(b'ro.product.vendor.device', b'ro.vendor.radio.midevice'),
    'vendor/lib64/libwvhidl.so': blob_fixup()
        .add_needed('libcrypto_shim.so'),
    'vendor/lib64/mediadrm/libwvdrmengine.so': blob_fixup()
        .add_needed('libcrypto_shim.so'),
}  # fmt: skip


def lib_fixup_vendor_suffix(lib: str, partition: str, *args, **kwargs):
    return f'{lib}_{partition}' if partition == 'vendor' else None


lib_fixups: lib_fixups_user_type = {
    **lib_fixups,
    (
        'com.qualcomm.qti.dpm.api@1.0',
        'libmmosal',
        'vendor.qti.hardware.wifidisplaysession@1.0',
        'vendor.qti.imsrtpservice@3.0',
    ): lib_fixup_vendor_suffix,
}

namespace_imports = [
    'hardware/qcom-caf/sm8250',
    'hardware/qcom-caf/wlan',
    'hardware/xiaomi',
    'vendor/qcom/opensource/commonsys-intf/display',
    'vendor/qcom/opensource/commonsys/display',
    'vendor/qcom/opensource/dataservices',
    'vendor/qcom/opensource/display',
    'vendor/xiaomi/sm8250-common',
]

module = ExtractUtilsModule(
    'sm8250-common',
    'xiaomi',
    blob_fixups=blob_fixups,
    lib_fixups=lib_fixups,
    namespace_imports=namespace_imports,
    bp_includes=[
        'proprietary-files/Android.ril.bp',
    ],
)


def write_ril_lib_deps(ctx, packages_ctx, *args, **kwargs):
    """Generate the dependencies of the library defined in ril/Android.bp"""
    _, _, libs = get_file_machine_bits_libs(
        f'{packages_ctx.vendor_prop_path}/vendor/lib64/libril-qc-hal-qmi-default.so',
        gen_deps=True,
    )
    deps = run_libs_fixup(
        packages_ctx.lib_fixups, remove_libs_so_ending(libs), 'vendor'
    )

    (
        BpBuilder(BpJSONEncoder(legacy=ctx.legacy))
        .set_rule_name('cc_defaults')
        .name('libril-qc-hal-qmi_deps')
        .set('target', {'android_arm64': {'shared_libs': deps}})
        .write(ctx.bp_out)
    )


module.proprietary_files[0].add_post_makefile_generation_fn(write_ril_lib_deps)

module.add_proprietary_file('proprietary-files-phone.txt').add_copy_files_guard(
    'TARGET_IS_TABLET', 'true', invert=True
)

if __name__ == '__main__':
    utils = ExtractUtils.device(module)
    utils.run()
