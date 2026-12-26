/*
 * PROJECT:     Orosi NTFS file system driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     FSCTL_FIND_FILES_BY_SID
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

NTSTATUS
NtfsFindFilesBySid(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IrpSp);
