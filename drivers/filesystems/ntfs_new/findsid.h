/*
 * PROJECT:     Orosi NTFS file system driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     FSCTL_FIND_FILES_BY_SID
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

NTSTATUS
NtfsQueryQuotaControl(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _Out_ PFILE_FS_CONTROL_INFORMATION Info,
    _Inout_ PULONG Length);

NTSTATUS
NtfsSetQuotaControl(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _In_ PFILE_OBJECT FileObject,
    _In_ PFILE_FS_CONTROL_INFORMATION Info,
    _Inout_ PULONG Length);

NTSTATUS
NtfsFindFilesBySid(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IrpSp);
