#!/bin/env python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

import common
import re

def FullOTA_InstallBegin(info):
  RemoveStockPartitions(info)
  return

def FullOTA_InstallEnd(info):
  OTA_InstallEnd(info)
  return

def IncrementalOTA_InstallEnd(info):
  OTA_InstallEnd(info)
  return

def AddImage(info, dir, basename, dest):
  data = info.input_zip.read(dir + "/" + basename)
  common.ZipWriteStr(info.output_zip, basename, data)
  info.script.Print("Patching {} image unconditionally...".format(dest.split('/')[-1]))
  info.script.AppendExtra('package_extract_file("%s", "%s");' % (basename, dest))

def ImageExists(info, dir, basename):
  try:
    info.input_zip.getinfo(dir + "/" + basename)
    return True
  except KeyError:
    return False

def OTA_InstallEnd(info):
  if ImageExists(info, "RADIO", "boot_ramdisk.img"):
    AddImage(info, "RADIO", "boot_ramdisk.img", "/dev/block/by-name/ramdisk")
  AddImage(info, "RADIO", "recovery_vendor.img", "/dev/block/by-name/recovery_vendor")
  return


STOCK_DYNAMIC_PARTITIONS = ["cust", "hw_product"]

def RemoveStockPartitions(info):
  if info.info_dict.get("use_dynamic_partitions") != "true":
    return
  if info.info_dict.get("super_metadata_device", "super") != "super":
    return
  partitions = info.info_dict.get("dynamic_partition_list", "").split()
  op_list = "".join("remove %s\n" % p for p in
                    sorted(set(partitions + STOCK_DYNAMIC_PARTITIONS)))
  common.ZipWriteStr(info.output_zip, "remove_stock_partitions_op_list", op_list)
  info.script.Print("Removing stock dynamic partitions...")
  info.script.AppendExtra('assert(update_dynamic_partitions('
                          'package_extract_file("remove_stock_partitions_op_list")));')
