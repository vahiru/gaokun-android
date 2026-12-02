#!/usr/bin/env -S PYTHONPATH=../../../tools/extract-utils python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# Copies the files in proprietary-files.txt from a gaokun3 build (an OTA zip,
# an extracted dump or a device over adb) into vendor/huawei/gaokun3 and writes
# its makefiles. The files are taken as they are: none needs a fixup.

from extract_utils.main import (
    ExtractUtils,
    ExtractUtilsModule,
)

module = ExtractUtilsModule(
    'gaokun3',
    'huawei',
)

if __name__ == '__main__':
    utils = ExtractUtils.device(module)
    utils.run()
