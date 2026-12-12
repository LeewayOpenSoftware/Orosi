/*
 * PROJECT:     Local Security Authority Server DLL
 * LICENSE:     GPL - See COPYING in the top level directory
 * FILE:        dll/win32/lsasrv/authpackage.c
 * PURPOSE:     Authentication package management routines
 * COPYRIGHT:   Copyright 2013 Eric Kohl
 */

#include "lsasrv.h"

#include <ndk/sefuncs.h>
#include <ndk/umfuncs.h>
#include <ndk/lpcfuncs.h>

typedef enum _LSA_TOKEN_INFORMATION_TYPE
{
    LsaTokenInformationNull,
    LsaTokenInformationV1
} LSA_TOKEN_INFORMATION_TYPE, *PLSA_TOKEN_INFORMATION_TYPE;

typedef struct _LSA_TOKEN_INFORMATION_NULL
{
    LARGE_INTEGER ExpirationTime;
    PTOKEN_GROUPS Groups;
} LSA_TOKEN_INFORMATION_NULL, *PLSA_TOKEN_INFORMATION_NULL;

typedef struct _LSA_TOKEN_INFORMATION_V1
{
    LARGE_INTEGER ExpirationTime;
    TOKEN_USER User;
    PTOKEN_GROUPS Groups;
    TOKEN_PRIMARY_GROUP PrimaryGroup;
    PTOKEN_PRIVILEGES Privileges;
    TOKEN_OWNER Owner;
    TOKEN_DEFAULT_DACL DefaultDacl;
} LSA_TOKEN_INFORMATION_V1, *PLSA_TOKEN_INFORMATION_V1;

typedef PVOID PLSA_CLIENT_REQUEST;

typedef NTSTATUS (NTAPI *PLSA_CREATE_LOGON_SESSION)(PLUID);
typedef NTSTATUS (NTAPI *PLSA_DELETE_LOGON_SESSION)(PLUID);
typedef NTSTATUS (NTAPI *PLSA_ADD_CREDENTIAL)(PLUID, ULONG, PLSA_STRING, PLSA_STRING);
typedef NTSTATUS (NTAPI *PLSA_GET_CREDENTIALS)(PLUID, ULONG, PULONG, BOOLEAN, PLSA_STRING, PULONG, PLSA_STRING);
typedef NTSTATUS (NTAPI *PLSA_DELETE_CREDENTIAL)(PLUID, ULONG, PLSA_STRING);
typedef PVOID (NTAPI *PLSA_ALLOCATE_LSA_HEAP)(ULONG);
typedef VOID (NTAPI *PLSA_FREE_LSA_HEAP)(PVOID);
typedef NTSTATUS (NTAPI *PLSA_ALLOCATE_CLIENT_BUFFER)(PLSA_CLIENT_REQUEST, ULONG, PVOID*);
typedef NTSTATUS (NTAPI *PLSA_FREE_CLIENT_BUFFER)(PLSA_CLIENT_REQUEST, PVOID);
typedef NTSTATUS (NTAPI *PLSA_COPY_TO_CLIENT_BUFFER)(PLSA_CLIENT_REQUEST, ULONG,
 PVOID, PVOID);
typedef NTSTATUS (NTAPI *PLSA_COPY_FROM_CLIENT_BUFFER)(PLSA_CLIENT_REQUEST,
 ULONG, PVOID, PVOID);

typedef struct _SECPKG_CLIENT_INFO
{
    LUID LogonId;
    ULONG ProcessID;
    ULONG ThreadID;
    BOOLEAN HasTcbPrivilege;
    BOOLEAN Impersonating;
    BOOLEAN Restricted;
    UCHAR ClientFlags;
    SECURITY_IMPERSONATION_LEVEL ImpersonationLevel;
    HANDLE ClientToken;
} SECPKG_CLIENT_INFO, *PSECPKG_CLIENT_INFO;

/* Must match SECPKG_CLIENT_FLAG_WOW64 in sdk/include/psdk/ntsecpkg.h */
#define SECPKG_CLIENT_FLAG_WOW64 0x01

/* Must keep the ntsecpkg.h (Windows SDK) layout the packages are built with */
C_ASSERT(FIELD_OFFSET(SECPKG_CLIENT_INFO, ImpersonationLevel) == 20);
C_ASSERT(sizeof(SECPKG_CLIENT_INFO) == 24 + sizeof(HANDLE));

typedef NTSTATUS (NTAPI *PLSA_GET_CLIENT_INFO)(PSECPKG_CLIENT_INFO);

typedef struct LSA_DISPATCH_TABLE
{
    PLSA_CREATE_LOGON_SESSION CreateLogonSession;
    PLSA_DELETE_LOGON_SESSION DeleteLogonSession;
    PLSA_ADD_CREDENTIAL AddCredential;
    PLSA_GET_CREDENTIALS GetCredentials;
    PLSA_DELETE_CREDENTIAL DeleteCredential;
    PLSA_ALLOCATE_LSA_HEAP AllocateLsaHeap;
    PLSA_FREE_LSA_HEAP FreeLsaHeap;
    PLSA_ALLOCATE_CLIENT_BUFFER AllocateClientBuffer;
    PLSA_FREE_CLIENT_BUFFER FreeClientBuffer;
    PLSA_COPY_TO_CLIENT_BUFFER CopyToClientBuffer;
    PLSA_COPY_FROM_CLIENT_BUFFER CopyFromClientBuffer;
} LSA_DISPATCH_TABLE, *PLSA_DISPATCH_TABLE;

typedef struct _LSA_SECPKG_FUNCTION_TABLE
{
    PLSA_CREATE_LOGON_SESSION CreateLogonSession;
    PLSA_DELETE_LOGON_SESSION DeleteLogonSession;
    PLSA_ADD_CREDENTIAL AddCredential;
    PLSA_GET_CREDENTIALS GetCredentials;
    PLSA_DELETE_CREDENTIAL DeleteCredential;
    PLSA_ALLOCATE_LSA_HEAP AllocateLsaHeap;
    PLSA_FREE_LSA_HEAP FreeLsaHeap;
    PLSA_ALLOCATE_CLIENT_BUFFER AllocateClientBuffer;
    PLSA_FREE_CLIENT_BUFFER FreeClientBuffer;
    PLSA_COPY_TO_CLIENT_BUFFER CopyToClientBuffer;
    PLSA_COPY_FROM_CLIENT_BUFFER CopyFromClientBuffer;
    PVOID ImpersonateClient;
    PVOID UnloadPackage;
    PVOID DuplicateHandle;
    PVOID SaveSupplementalCredentials;
    PVOID CreateThread;
    PLSA_GET_CLIENT_INFO GetClientInfo;
} LSA_SECPKG_FUNCTION_TABLE, *PLSA_SECPKG_FUNCTION_TABLE;


typedef NTSTATUS (NTAPI *PLSA_AP_INITIALIZE_PACKAGE)(ULONG, PLSA_DISPATCH_TABLE,
 PLSA_STRING, PLSA_STRING, PLSA_STRING *);
typedef NTSTATUS (NTAPI *PLSA_AP_CALL_PACKAGE_INTERNAL)(PLSA_CLIENT_REQUEST, PVOID, PVOID,
 ULONG, PVOID *, PULONG, PNTSTATUS);
typedef NTSTATUS (NTAPI *PLSA_AP_CALL_PACKAGE_PASSTHROUGH)(PLSA_CLIENT_REQUEST,
 PVOID, PVOID, ULONG, PVOID *, PULONG, PNTSTATUS);
typedef NTSTATUS (NTAPI *PLSA_AP_CALL_PACKAGE_UNTRUSTED)(PLSA_CLIENT_REQUEST,
 PVOID, PVOID, ULONG, PVOID *, PULONG, PNTSTATUS);
typedef VOID (NTAPI *PLSA_AP_LOGON_TERMINATED)(PLUID);
typedef NTSTATUS (NTAPI *PLSA_AP_LOGON_USER_EX2)(PLSA_CLIENT_REQUEST,
 SECURITY_LOGON_TYPE, PVOID, PVOID, ULONG, PVOID *, PULONG, PLUID, PNTSTATUS,
 PLSA_TOKEN_INFORMATION_TYPE, PVOID *, PUNICODE_STRING *, PUNICODE_STRING *,
 PUNICODE_STRING *, PVOID /*PSECPKG_PRIMARY_CRED*/, PVOID /*PSECPKG_SUPPLEMENTAL_CRED_ARRAY **/);
typedef NTSTATUS (NTAPI *PLSA_AP_LOGON_USER_EX)(PLSA_CLIENT_REQUEST,
 SECURITY_LOGON_TYPE, PVOID, PVOID, ULONG, PVOID *, PULONG, PLUID, PNTSTATUS,
 PLSA_TOKEN_INFORMATION_TYPE, PVOID *, PUNICODE_STRING *, PUNICODE_STRING *,
 PUNICODE_STRING *);

typedef NTSTATUS (NTAPI *PLSA_AP_LOGON_USER_INTERNAL)(PLSA_CLIENT_REQUEST, SECURITY_LOGON_TYPE,
 PVOID, PVOID, ULONG, PVOID *, PULONG, PLUID, PNTSTATUS, PLSA_TOKEN_INFORMATION_TYPE,
 PVOID *, PUNICODE_STRING *, PUNICODE_STRING *);

typedef struct _AUTH_PACKAGE
{
    LIST_ENTRY Entry;
    PSTRING Name;
    ULONG Id;
    PVOID ModuleHandle;

    PLSA_AP_INITIALIZE_PACKAGE LsaApInitializePackage;
    PLSA_AP_CALL_PACKAGE_INTERNAL LsaApCallPackage;
    PLSA_AP_CALL_PACKAGE_PASSTHROUGH LsaApCallPackagePassthrough;
    PLSA_AP_CALL_PACKAGE_UNTRUSTED LsaApCallPackageUntrusted;
    PLSA_AP_LOGON_TERMINATED LsaApLogonTerminated;
    PLSA_AP_LOGON_USER_EX2 LsaApLogonUserEx2;
    PLSA_AP_LOGON_USER_EX LsaApLogonUserEx;
    PLSA_AP_LOGON_USER_INTERNAL LsaApLogonUser;
} AUTH_PACKAGE, *PAUTH_PACKAGE;

VOID
NTAPI
LsaIFree_LSAPR_PRIVILEGE_SET(IN PLSAPR_PRIVILEGE_SET Ptr);

typedef wchar_t *PSAMPR_SERVER_NAME;
typedef void *SAMPR_HANDLE;

typedef struct _SAMPR_SID_INFORMATION
{
    PRPC_SID SidPointer;
} SAMPR_SID_INFORMATION, *PSAMPR_SID_INFORMATION;

typedef struct _SAMPR_PSID_ARRAY
{
    unsigned long Count;
    PSAMPR_SID_INFORMATION Sids;
} SAMPR_PSID_ARRAY, *PSAMPR_PSID_ARRAY;

NTSTATUS
NTAPI
SamIConnect(
    PSAMPR_SERVER_NAME ServerName,
    SAMPR_HANDLE *ServerHandle,
    ACCESS_MASK DesiredAccess,
    BOOLEAN Trusted);

VOID
NTAPI
SamIFree_SAMPR_ULONG_ARRAY(
    PSAMPR_ULONG_ARRAY Ptr);

NTSTATUS
__stdcall
SamrCloseHandle(
    SAMPR_HANDLE *SamHandle);

NTSTATUS
__stdcall
SamrOpenDomain(
    SAMPR_HANDLE ServerHandle,
    ACCESS_MASK DesiredAccess,
    PRPC_SID DomainId,
    SAMPR_HANDLE *DomainHandle);

NTSTATUS
__stdcall
SamrGetAliasMembership(
    SAMPR_HANDLE DomainHandle,
    PSAMPR_PSID_ARRAY SidArray,
    PSAMPR_ULONG_ARRAY Membership);


/* GLOBALS *****************************************************************/

static LIST_ENTRY PackageListHead;
static ULONG PackageId;
static LSA_SECPKG_FUNCTION_TABLE DispatchTable;
static DWORD LsapClientTlsIndex = TLS_OUT_OF_INDEXES;

#define CONST_LUID(x1, x2) {x1, x2}
static const LUID SeChangeNotifyPrivilege = CONST_LUID(SE_CHANGE_NOTIFY_PRIVILEGE, 0);
static const LUID SeCreateGlobalPrivilege = CONST_LUID(SE_CREATE_GLOBAL_PRIVILEGE, 0);
static const LUID SeImpersonatePrivilege = CONST_LUID(SE_IMPERSONATE_PRIVILEGE, 0);


/* FUNCTIONS ***************************************************************/

static
NTSTATUS
NTAPI
LsapAddAuthPackage(IN PWSTR ValueName,
                   IN ULONG ValueType,
                   IN PVOID ValueData,
                   IN ULONG ValueLength,
                   IN PVOID Context,
                   IN PVOID EntryContext)
{
    PAUTH_PACKAGE Package = NULL;
    UNICODE_STRING PackageName;
    STRING ProcName;
    PULONG Id;
    NTSTATUS Status = STATUS_SUCCESS;

    TRACE("LsapAddAuthPackage()\n");

    PackageName.Length = (USHORT)ValueLength - sizeof(WCHAR);
    PackageName.MaximumLength = (USHORT)ValueLength;
    PackageName.Buffer = ValueData;

    Id = (PULONG)Context;

    Package = RtlAllocateHeap(RtlGetProcessHeap(),
                                  HEAP_ZERO_MEMORY,
                                  sizeof(AUTH_PACKAGE));
    if (Package == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = LdrLoadDll(NULL,
                        NULL,
                        &PackageName,
                        &Package->ModuleHandle);
    if (!NT_SUCCESS(Status))
    {
        TRACE("LdrLoadDll failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    RtlInitAnsiString(&ProcName, "LsaApInitializePackage");
    Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                    &ProcName,
                                    0,
                                    (PVOID *)&Package->LsaApInitializePackage);
    if (!NT_SUCCESS(Status))
    {
        TRACE("LdrGetProcedureAddress() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    RtlInitAnsiString(&ProcName, "LsaApCallPackage");
    Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                    &ProcName,
                                    0,
                                    (PVOID *)&Package->LsaApCallPackage);
    if (!NT_SUCCESS(Status))
    {
        TRACE("LdrGetProcedureAddress() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    RtlInitAnsiString(&ProcName, "LsaApCallPackagePassthrough");
    Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                    &ProcName,
                                    0,
                                    (PVOID *)&Package->LsaApCallPackagePassthrough);
    if (!NT_SUCCESS(Status))
    {
        TRACE("LdrGetProcedureAddress() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    RtlInitAnsiString(&ProcName, "LsaApCallPackageUntrusted");
    Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                    &ProcName,
                                    0,
                                    (PVOID *)&Package->LsaApCallPackageUntrusted);
    if (!NT_SUCCESS(Status))
    {
        TRACE("LdrGetProcedureAddress() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    RtlInitAnsiString(&ProcName, "LsaApLogonTerminated");
    Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                    &ProcName,
                                    0,
                                    (PVOID *)&Package->LsaApLogonTerminated);
    if (!NT_SUCCESS(Status))
    {
        TRACE("LdrGetProcedureAddress() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    RtlInitAnsiString(&ProcName, "LsaApLogonUserEx2");
    Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                    &ProcName,
                                    0,
                                    (PVOID *)&Package->LsaApLogonUserEx2);
    if (!NT_SUCCESS(Status))
    {
        RtlInitAnsiString(&ProcName, "LsaApLogonUserEx");
        Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                        &ProcName,
                                        0,
                                        (PVOID *)&Package->LsaApLogonUserEx);
        if (!NT_SUCCESS(Status))
        {
            RtlInitAnsiString(&ProcName, "LsaApLogonUser");
            Status = LdrGetProcedureAddress(Package->ModuleHandle,
                                            &ProcName,
                                            0,
                                            (PVOID *)&Package->LsaApLogonUser);
            if (!NT_SUCCESS(Status))
            {
                TRACE("LdrGetProcedureAddress() failed (Status 0x%08lx)\n", Status);
                goto done;
            }
        }
    }

    /* Initialize the current package */
    Status = Package->LsaApInitializePackage(*Id,
                                             (PLSA_DISPATCH_TABLE)&DispatchTable,
                                             NULL,
                                             NULL,
                                             &Package->Name);
    if (!NT_SUCCESS(Status))
    {
        TRACE("Package->LsaApInitializePackage() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    TRACE("Package Name: %s\n", Package->Name->Buffer);

    Package->Id = *Id;
    (*Id)++;

    InsertTailList(&PackageListHead, &Package->Entry);

done:
    if (!NT_SUCCESS(Status))
    {
        if (Package != NULL)
        {
            if (Package->ModuleHandle != NULL)
                LdrUnloadDll(Package->ModuleHandle);

            if (Package->Name != NULL)
            {
                if (Package->Name->Buffer != NULL)
                    RtlFreeHeap(RtlGetProcessHeap(), 0, Package->Name->Buffer);

                RtlFreeHeap(RtlGetProcessHeap(), 0, Package->Name);
            }

            RtlFreeHeap(RtlGetProcessHeap(), 0, Package);
        }
    }

    return Status;
}


static
PAUTH_PACKAGE
LsapGetAuthenticationPackage(IN ULONG PackageId)
{
    PLIST_ENTRY ListEntry;
    PAUTH_PACKAGE Package;

    ListEntry = PackageListHead.Flink;
    while (ListEntry != &PackageListHead)
    {
        Package = CONTAINING_RECORD(ListEntry, AUTH_PACKAGE, Entry);

        if (Package->Id == PackageId)
        {
            return Package;
        }

        ListEntry = ListEntry->Flink;
    }

    return NULL;
}


PVOID
NTAPI
LsapAllocateHeap(IN ULONG Length)
{
    return RtlAllocateHeap(RtlGetProcessHeap(), 0, Length);
}


PVOID
NTAPI
LsapAllocateHeapZero(IN ULONG Length)
{
    return RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
}


VOID
NTAPI
LsapFreeHeap(IN PVOID Base)
{
    RtlFreeHeap(RtlGetProcessHeap(), 0, Base);
}


static
NTSTATUS
NTAPI
LsapAllocateClientBuffer(IN PLSA_CLIENT_REQUEST ClientRequest,
                         IN ULONG LengthRequired,
                         OUT PVOID *ClientBaseAddress)
{
    PLSAP_LOGON_CONTEXT LogonContext;
    SIZE_T Length;

    *ClientBaseAddress = NULL;

    LogonContext = (PLSAP_LOGON_CONTEXT)ClientRequest;

    Length = LengthRequired;
    /* Keep WoW64 client buffers inside the 32-bit range. This kernel reads
       ZeroBits N (1..21) as "top N bits of the low 32 zeroed" and rejects
       32, so 1 is the widest usable constraint (below 2 GB). */
    return NtAllocateVirtualMemory(LogonContext->ClientProcessHandle,
                                   ClientBaseAddress,
                                   LogonContext->ClientWow64 ? 1 : 0,
                                   &Length,
                                   MEM_COMMIT,
                                   PAGE_READWRITE);
}


static
NTSTATUS
NTAPI
LsapFreeClientBuffer(IN PLSA_CLIENT_REQUEST ClientRequest,
                     IN PVOID ClientBaseAddress)
{
    PLSAP_LOGON_CONTEXT LogonContext;
    SIZE_T Length;

    if (ClientBaseAddress == NULL)
        return STATUS_SUCCESS;

    LogonContext = (PLSAP_LOGON_CONTEXT)ClientRequest;

    Length = 0;
    return NtFreeVirtualMemory(LogonContext->ClientProcessHandle,
                               &ClientBaseAddress,
                               &Length,
                               MEM_RELEASE);
}


static
NTSTATUS
NTAPI
LsapCopyToClientBuffer(IN PLSA_CLIENT_REQUEST ClientRequest,
                       IN ULONG Length,
                       IN PVOID ClientBaseAddress,
                       IN PVOID BufferToCopy)
{
    PLSAP_LOGON_CONTEXT LogonContext;

    LogonContext = (PLSAP_LOGON_CONTEXT)ClientRequest;

    return NtWriteVirtualMemory(LogonContext->ClientProcessHandle,
                                ClientBaseAddress,
                                BufferToCopy,
                                Length,
                                NULL);
}


static
NTSTATUS
NTAPI
LsapCopyFromClientBuffer(IN PLSA_CLIENT_REQUEST ClientRequest,
                         IN ULONG Length,
                         IN PVOID BufferToCopy,
                         IN PVOID ClientBaseAddress)
{
    PLSAP_LOGON_CONTEXT LogonContext;

    LogonContext = (PLSAP_LOGON_CONTEXT)ClientRequest;

    return NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                               ClientBaseAddress,
                               BufferToCopy,
                               Length,
                               NULL);
}


/* The client and its pending request, for the packages' GetClientInfo during one call */
typedef struct _LSAP_CLIENT_CALL
{
    PLSAP_LOGON_CONTEXT LogonContext;
    PPORT_MESSAGE Message;
} LSAP_CLIENT_CALL, *PLSAP_CLIENT_CALL;

static
VOID
LsapSetClientContext(
    _In_opt_ PLSAP_CLIENT_CALL Call)
{
    if (LsapClientTlsIndex != TLS_OUT_OF_INDEXES)
        TlsSetValue(LsapClientTlsIndex, Call);
}


/* Who sent the request. The identity comes from impersonating the ALPC message (what the
   kernel captured); whether the client thread impersonates, and at what level, from its token. */
static
BOOLEAN
LsapIsRestrictedToken(
    _In_ HANDLE TokenHandle)
{
    ULONG Dummy, Length = 0;

    NtQueryInformationToken(TokenHandle, TokenRestrictedSids, &Dummy, 0, &Length);
    return Length > FIELD_OFFSET(TOKEN_GROUPS, Groups);
}


static
VOID
LsapQueryCaller(
    _In_ PPORT_MESSAGE Message,
    _Inout_ PSECPKG_CLIENT_INFO ClientInfo)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    TOKEN_STATISTICS Statistics;
    HANDLE ThreadHandle, TokenHandle, NoToken = NULL;
    LUID AnonymousLogonId = ANONYMOUS_LOGON_LUID;
    BOOLEAN Resolved = FALSE;
    ULONG Length;
    NTSTATUS Status;

    ClientInfo->ThreadID = HandleToUlong(Message->ClientId.UniqueThread);
    ClientInfo->ImpersonationLevel = SecurityImpersonation;

    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    Status = NtOpenThread(&ThreadHandle, THREAD_QUERY_INFORMATION, &ObjectAttributes, &Message->ClientId);
    if (NT_SUCCESS(Status))
    {
        Status = NtOpenThreadToken(ThreadHandle, TOKEN_QUERY, TRUE, &TokenHandle);
        if (Status == STATUS_CANT_OPEN_ANONYMOUS)
        {
            /* An anonymous token can be neither opened nor impersonated through the port */
            ClientInfo->Impersonating = TRUE;
            ClientInfo->ImpersonationLevel = SecurityAnonymous;
            ClientInfo->LogonId = AnonymousLogonId;
            ClientInfo->Restricted = FALSE;
            NtClose(ThreadHandle);
            return;
        }
        if (NT_SUCCESS(Status))
        {
            if (NT_SUCCESS(NtQueryInformationToken(TokenHandle, TokenStatistics, &Statistics,
                                                   sizeof(Statistics), &Length)))
            {
                ClientInfo->Impersonating = TRUE;
                ClientInfo->ImpersonationLevel = Statistics.ImpersonationLevel;
            }
            else
            {
                ClientInfo->Impersonating = TRUE;
            }
            NtClose(TokenHandle);
        }
        else if (Status != STATUS_NO_TOKEN)
        {
            ClientInfo->Impersonating = TRUE;
        }
        NtClose(ThreadHandle);
    }
    else
    {
        ClientInfo->Impersonating = TRUE;
    }

    Status = NtAlpcImpersonateClientOfPort(LsapGetAuthPortHandle(), Message, NULL);
    if (NT_SUCCESS(Status))
    {
        if (NT_SUCCESS(NtOpenThreadToken(NtCurrentThread(), TOKEN_QUERY, TRUE, &TokenHandle)))
        {
            if (NT_SUCCESS(NtQueryInformationToken(TokenHandle, TokenStatistics, &Statistics,
                                                   sizeof(Statistics), &Length)))
            {
                ClientInfo->LogonId = Statistics.AuthenticationId;
                ClientInfo->Restricted = LsapIsRestrictedToken(TokenHandle);
                Resolved = TRUE;
            }
            NtClose(TokenHandle);
        }
        NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &NoToken, sizeof(NoToken));
    }

    /* The process LogonId stands only for a caller known not to impersonate */
    if (!Resolved && ClientInfo->Impersonating)
    {
        ClientInfo->ImpersonationLevel = SecurityAnonymous;
        ClientInfo->LogonId = AnonymousLogonId;
        ClientInfo->Restricted = FALSE;
    }
}


static
NTSTATUS
NTAPI
LsapGetClientInfo(
    _Out_ PSECPKG_CLIENT_INFO ClientInfo)
{
    PLSAP_CLIENT_CALL Call = NULL;
    PLSAP_LOGON_CONTEXT LogonContext;
    PROCESS_BASIC_INFORMATION ProcessInfo;
    TOKEN_STATISTICS Statistics;
    HANDLE TokenHandle;
    ULONG Length;
    NTSTATUS Status;

    if (LsapClientTlsIndex != TLS_OUT_OF_INDEXES)
        Call = TlsGetValue(LsapClientTlsIndex);

    if (Call == NULL || Call->LogonContext == NULL)
        return STATUS_INVALID_PARAMETER;
    LogonContext = Call->LogonContext;

    RtlZeroMemory(ClientInfo, sizeof(*ClientInfo));

    Status = NtQueryInformationProcess(LogonContext->ClientProcessHandle,
                                       ProcessBasicInformation,
                                       &ProcessInfo,
                                       sizeof(ProcessInfo),
                                       NULL);
    if (NT_SUCCESS(Status))
        ClientInfo->ProcessID = (ULONG)ProcessInfo.UniqueProcessId;

    Status = NtOpenProcessToken(LogonContext->ClientProcessHandle,
                                TOKEN_QUERY,
                                &TokenHandle);
    if (NT_SUCCESS(Status))
    {
        Status = NtQueryInformationToken(TokenHandle,
                                         TokenStatistics,
                                         &Statistics,
                                         sizeof(Statistics),
                                         &Length);
        if (NT_SUCCESS(Status))
            ClientInfo->LogonId = Statistics.AuthenticationId;
        ClientInfo->Restricted = LsapIsRestrictedToken(TokenHandle);

        NtClose(TokenHandle);
    }

    ClientInfo->HasTcbPrivilege = (BOOLEAN)LsapIsTrustedClient(LogonContext->ClientProcessHandle);

#ifdef __REACTOS__
    /* Hand the connection's width verdict to the package (see ntsecpkg.h) */
    if (LogonContext->ClientWow64)
        ClientInfo->ClientFlags |= SECPKG_CLIENT_FLAG_WOW64;
#endif

    /* The process token is the fallback; the request's own token wins */
    if (Call->Message != NULL)
        LsapQueryCaller(Call->Message, ClientInfo);

    return STATUS_SUCCESS;
}


NTSTATUS
LsapInitAuthPackages(VOID)
{
    RTL_QUERY_REGISTRY_TABLE AuthPackageTable[] = {
    {LsapAddAuthPackage, 0, L"Authentication Packages", NULL, REG_NONE, NULL, 0},
    {NULL, 0, NULL, NULL, REG_NONE, NULL, 0}};

    NTSTATUS Status;

    InitializeListHead(&PackageListHead);
    PackageId = 0;

    /* Initialize the dispatch table */
    DispatchTable.CreateLogonSession = &LsapCreateLogonSession;
    DispatchTable.DeleteLogonSession = &LsapDeleteLogonSession;
    DispatchTable.AddCredential = &LsapAddCredential;
    DispatchTable.GetCredentials = &LsapGetCredentials;
    DispatchTable.DeleteCredential = &LsapDeleteCredential;
    DispatchTable.AllocateLsaHeap = &LsapAllocateHeapZero;
    DispatchTable.FreeLsaHeap = &LsapFreeHeap;
    DispatchTable.AllocateClientBuffer = &LsapAllocateClientBuffer;
    DispatchTable.FreeClientBuffer = &LsapFreeClientBuffer;
    DispatchTable.CopyToClientBuffer = &LsapCopyToClientBuffer;
    DispatchTable.CopyFromClientBuffer = &LsapCopyFromClientBuffer;
    DispatchTable.GetClientInfo = &LsapGetClientInfo;

    LsapClientTlsIndex = TlsAlloc();

    /* Add registered authentication packages */
    Status = RtlQueryRegistryValues(RTL_REGISTRY_CONTROL,
                                    L"Lsa",
                                    AuthPackageTable,
                                    &PackageId,
                                    NULL);

    return Status;
}


NTSTATUS
LsapLookupAuthenticationPackage(PLSA_API_MSG RequestMsg,
                                PLSAP_LOGON_CONTEXT LogonContext)
{
    PLIST_ENTRY ListEntry;
    PAUTH_PACKAGE Package;
    ULONG PackageNameLength;
    PCHAR PackageName;

    TRACE("(%p %p)\n", RequestMsg, LogonContext);

    PackageNameLength = RequestMsg->LookupAuthenticationPackage.Request.PackageNameLength;
    PackageName = RequestMsg->LookupAuthenticationPackage.Request.PackageName;

    TRACE("PackageName: %s\n", PackageName);

    ListEntry = PackageListHead.Flink;
    while (ListEntry != &PackageListHead)
    {
        Package = CONTAINING_RECORD(ListEntry, AUTH_PACKAGE, Entry);

        if ((PackageNameLength == Package->Name->Length) &&
            (_strnicmp(PackageName, Package->Name->Buffer, Package->Name->Length) == 0))
        {
            RequestMsg->LookupAuthenticationPackage.Reply.Package = Package->Id;
            return STATUS_SUCCESS;
        }

        ListEntry = ListEntry->Flink;
    }

    return STATUS_NO_SUCH_PACKAGE;
}


VOID
LsapTerminateLogon(
    _In_ PLUID LogonId)
{
    PLIST_ENTRY ListEntry;
    PAUTH_PACKAGE Package;

    ListEntry = PackageListHead.Flink;
    while (ListEntry != &PackageListHead)
    {
        Package = CONTAINING_RECORD(ListEntry, AUTH_PACKAGE, Entry);

        Package->LsaApLogonTerminated(LogonId);

        ListEntry = ListEntry->Flink;
    }
}


NTSTATUS
LsapCallAuthenticationPackage(PLSA_API_MSG RequestMsg,
                              PLSAP_LOGON_CONTEXT LogonContext)
{
    LSAP_CLIENT_CALL Call;
    PAUTH_PACKAGE Package;
    PVOID LocalBuffer = NULL;
    ULONG PackageId;
    NTSTATUS Status;

    TRACE("(%p %p)\n", RequestMsg, LogonContext);

    PackageId = RequestMsg->CallAuthenticationPackage.Request.AuthenticationPackage;

    /* Get the right authentication package */
    Package = LsapGetAuthenticationPackage(PackageId);
    if (Package == NULL)
    {
        TRACE("LsapGetAuthenticationPackage() failed to find a package\n");
        return STATUS_NO_SUCH_PACKAGE;
    }

    if (RequestMsg->CallAuthenticationPackage.Request.SubmitBufferLength > 0)
    {
        LocalBuffer = RtlAllocateHeap(RtlGetProcessHeap(),
                                      HEAP_ZERO_MEMORY,
                                      RequestMsg->CallAuthenticationPackage.Request.SubmitBufferLength);
        if (LocalBuffer == NULL)
        {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        Status = NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                                     RequestMsg->CallAuthenticationPackage.Request.ProtocolSubmitBuffer,
                                     LocalBuffer,
                                     RequestMsg->CallAuthenticationPackage.Request.SubmitBufferLength,
                                     NULL);
        if (!NT_SUCCESS(Status))
        {
            TRACE("NtReadVirtualMemory() failed (Status 0x%08lx)\n", Status);
            RtlFreeHeap(RtlGetProcessHeap(), 0, LocalBuffer);
            return Status;
        }
    }

    Call.LogonContext = LogonContext;
    Call.Message = &RequestMsg->h;
    LsapSetClientContext(&Call);

    if (LogonContext->TrustedCaller)
        Status = Package->LsaApCallPackage((PLSA_CLIENT_REQUEST)LogonContext,
                                           LocalBuffer,
                                           RequestMsg->CallAuthenticationPackage.Request.ProtocolSubmitBuffer,
                                           RequestMsg->CallAuthenticationPackage.Request.SubmitBufferLength,
                                           &RequestMsg->CallAuthenticationPackage.Reply.ProtocolReturnBuffer,
                                           &RequestMsg->CallAuthenticationPackage.Reply.ReturnBufferLength,
                                           &RequestMsg->CallAuthenticationPackage.Reply.ProtocolStatus);
    else
        Status = Package->LsaApCallPackageUntrusted((PLSA_CLIENT_REQUEST)LogonContext,
                                                    LocalBuffer,
                                                    RequestMsg->CallAuthenticationPackage.Request.ProtocolSubmitBuffer,
                                                    RequestMsg->CallAuthenticationPackage.Request.SubmitBufferLength,
                                                    &RequestMsg->CallAuthenticationPackage.Reply.ProtocolReturnBuffer,
                                                    &RequestMsg->CallAuthenticationPackage.Reply.ReturnBufferLength,
                                                    &RequestMsg->CallAuthenticationPackage.Reply.ProtocolStatus);

    LsapSetClientContext(NULL);

    if (!NT_SUCCESS(Status))
    {
        TRACE("Package->LsaApCallPackage() failed (Status 0x%08lx)\n", Status);
    }

    if (LocalBuffer != NULL)
        RtlFreeHeap(RtlGetProcessHeap(), 0, LocalBuffer);

    return Status;
}


/* 32-bit TOKEN_GROUPS wire layout for WoW64 clients (see wow64.c). */
typedef struct _LSAP_SID_AND_ATTRIBUTES32
{
    ULONG Sid;
    ULONG Attributes;
} LSAP_SID_AND_ATTRIBUTES32, *PLSAP_SID_AND_ATTRIBUTES32;

typedef struct _LSAP_TOKEN_GROUPS32
{
    ULONG GroupCount;
    LSAP_SID_AND_ATTRIBUTES32 Groups[ANYSIZE_ARRAY];
} LSAP_TOKEN_GROUPS32, *PLSAP_TOKEN_GROUPS32;

static
NTSTATUS
LsapCopyLocalGroups(
    IN PLSAP_LOGON_CONTEXT LogonContext,
    IN PTOKEN_GROUPS ClientGroups,
    IN ULONG ClientGroupsCount,
    OUT PTOKEN_GROUPS *TokenGroups)
{
    ULONG LocalGroupsLength = 0;
    PTOKEN_GROUPS LocalGroups = NULL;
    ULONG SidHeaderLength = 0;
    PSID SidHeader = NULL;
    PSID SrcSid, DstSid;
    ULONG SidLength;
    ULONG AllocatedSids = 0;
    ULONG i;
    NTSTATUS Status;
    BOOLEAN Wow64 = LogonContext->ClientWow64;
    PLSAP_TOKEN_GROUPS32 Groups32 = NULL;
    ULONG Attributes;

    /* The count comes from the client request; cap it on every path so the
       size math below cannot wrap and the fill loop stays inside the
       allocation. */
    if (ClientGroupsCount > 1024)
        return STATUS_INVALID_PARAMETER;

    LocalGroupsLength = sizeof(TOKEN_GROUPS) +
                        (ClientGroupsCount - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);
    LocalGroups = RtlAllocateHeap(RtlGetProcessHeap(),
                                  HEAP_ZERO_MEMORY,
                                  LocalGroupsLength);
    if (LocalGroups == NULL)
    {
        TRACE("RtlAllocateHeap() failed\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (Wow64)
    {
        /* The client buffer holds a 32-bit TOKEN_GROUPS; read it raw and
           convert the descriptors. Every SID pointer is a client address. */
        ULONG WireLength = sizeof(LSAP_TOKEN_GROUPS32) +
                           (ClientGroupsCount - ANYSIZE_ARRAY) * sizeof(LSAP_SID_AND_ATTRIBUTES32);

        Groups32 = RtlAllocateHeap(RtlGetProcessHeap(),
                                   HEAP_ZERO_MEMORY,
                                   WireLength);
        if (Groups32 == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto done;
        }

        Status = NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                                     ClientGroups,
                                     Groups32,
                                     WireLength,
                                     NULL);
        if (!NT_SUCCESS(Status))
            goto done;
    }
    else
    {
        Status = NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                                     ClientGroups,
                                     LocalGroups,
                                     LocalGroupsLength,
                                     NULL);
        if (!NT_SUCCESS(Status))
            goto done;
    }

    /* The in-buffer GroupCount is client-controlled; only the request count
       matches what was read and what the fill loop below writes. */
    LocalGroups->GroupCount = ClientGroupsCount;

    SidHeaderLength  = RtlLengthRequiredSid(0);
    SidHeader = RtlAllocateHeap(RtlGetProcessHeap(),
                                HEAP_ZERO_MEMORY,
                                SidHeaderLength);
    if (SidHeader == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }

    for (i = 0; i < ClientGroupsCount; i++)
    {
        if (Wow64)
        {
            SrcSid = UlongToPtr(Groups32->Groups[i].Sid);
            Attributes = Groups32->Groups[i].Attributes;
        }
        else
        {
            SrcSid = LocalGroups->Groups[i].Sid;
            Attributes = LocalGroups->Groups[i].Attributes;
        }

        Status = NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                                     SrcSid,
                                     SidHeader,
                                     SidHeaderLength,
                                     NULL);
        if (!NT_SUCCESS(Status))
            goto done;

        SidLength = RtlLengthSid(SidHeader);
        TRACE("Sid %lu: Length %lu\n", i, SidLength);

        DstSid = RtlAllocateHeap(RtlGetProcessHeap(),
                                 HEAP_ZERO_MEMORY,
                                 SidLength);
        if (DstSid == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto done;
        }

        Status = NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                                     SrcSid,
                                     DstSid,
                                     SidLength,
                                     NULL);
        if (!NT_SUCCESS(Status))
        {
            RtlFreeHeap(RtlGetProcessHeap(), 0, DstSid);
            goto done;
        }

        LocalGroups->Groups[i].Sid = DstSid;
        LocalGroups->Groups[i].Attributes = Attributes;
        AllocatedSids++;
    }

    *TokenGroups = LocalGroups;

done:
    if (Groups32 != NULL)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Groups32);

    if (SidHeader != NULL)
        RtlFreeHeap(RtlGetProcessHeap(), 0, SidHeader);

    if (!NT_SUCCESS(Status))
    {
        if (LocalGroups != NULL)
        {
            for (i = 0; i < AllocatedSids; i++)
                RtlFreeHeap(RtlGetProcessHeap(), 0, LocalGroups->Groups[i].Sid);

            RtlFreeHeap(RtlGetProcessHeap(), 0, LocalGroups);
        }
    }

    return Status;
}


static
NTSTATUS
LsapAddLocalGroups(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType,
    IN PTOKEN_GROUPS LocalGroups)
{
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    PTOKEN_GROUPS Groups;
    ULONG Length;
    ULONG i;
    ULONG j;

    if (LocalGroups == NULL || LocalGroups->GroupCount == 0)
        return STATUS_SUCCESS;

    if (TokenInformationType == LsaTokenInformationV1)
    {
        TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

        if (TokenInfo1->Groups != NULL)
        {
            Length = sizeof(TOKEN_GROUPS) +
                     (LocalGroups->GroupCount + TokenInfo1->Groups->GroupCount - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);

            Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
            if (Groups == NULL)
            {
                ERR("Group buffer allocation failed!\n");
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            Groups->GroupCount = LocalGroups->GroupCount + TokenInfo1->Groups->GroupCount;

            for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
            {
                Groups->Groups[i].Sid = TokenInfo1->Groups->Groups[i].Sid;
                Groups->Groups[i].Attributes = TokenInfo1->Groups->Groups[i].Attributes;
            }

            for (j = 0; j < LocalGroups->GroupCount; i++, j++)
            {
                Groups->Groups[i].Sid = LocalGroups->Groups[j].Sid;
                Groups->Groups[i].Attributes = LocalGroups->Groups[j].Attributes;
                LocalGroups->Groups[j].Sid = NULL;
            }

            RtlFreeHeap(RtlGetProcessHeap(), 0, TokenInfo1->Groups);

            TokenInfo1->Groups = Groups;
        }
        else
        {
            Length = sizeof(TOKEN_GROUPS) +
                     (LocalGroups->GroupCount - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);

            Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
            if (Groups == NULL)
            {
                ERR("Group buffer allocation failed!\n");
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            Groups->GroupCount = LocalGroups->GroupCount;

            for (i = 0; i < LocalGroups->GroupCount; i++)
            {
                Groups->Groups[i].Sid = LocalGroups->Groups[i].Sid;
                Groups->Groups[i].Attributes = LocalGroups->Groups[i].Attributes;
            }

            TokenInfo1->Groups = Groups;
        }
    }
    else
    {
        FIXME("TokenInformationType %d is not supported!\n", TokenInformationType);
        return STATUS_NOT_IMPLEMENTED;
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
LsapAddDefaultGroups(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType,
    IN SECURITY_LOGON_TYPE LogonType)
{
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    PTOKEN_GROUPS Groups;
    ULONG i, Length;
    PSID SrcSid;

    if (TokenInformationType == LsaTokenInformationV1)
    {
        TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

        if (TokenInfo1->Groups != NULL)
        {
            Length = sizeof(TOKEN_GROUPS) +
                     (TokenInfo1->Groups->GroupCount + 2 - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);

            Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
            if (Groups == NULL)
            {
                ERR("Group buffer allocation failed!\n");
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            Groups->GroupCount = TokenInfo1->Groups->GroupCount;

            for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
            {
                Groups->Groups[i].Sid = TokenInfo1->Groups->Groups[i].Sid;
                Groups->Groups[i].Attributes = TokenInfo1->Groups->Groups[i].Attributes;
            }

            RtlFreeHeap(RtlGetProcessHeap(), 0, TokenInfo1->Groups);

            TokenInfo1->Groups = Groups;

        }
        else
        {
            Length = sizeof(TOKEN_GROUPS) +
                     (2 - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);

            Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
            if (Groups == NULL)
            {
                ERR("Group buffer allocation failed!\n");
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            TokenInfo1->Groups = Groups;
        }

        /* Append the World SID (aka Everyone) */
        Length = RtlLengthSid(LsapWorldSid);
        Groups->Groups[Groups->GroupCount].Sid = RtlAllocateHeap(RtlGetProcessHeap(),
                                                                 HEAP_ZERO_MEMORY,
                                                                 Length);
        if (Groups->Groups[Groups->GroupCount].Sid == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlCopyMemory(Groups->Groups[Groups->GroupCount].Sid,
                      LsapWorldSid,
                      Length);

        Groups->Groups[Groups->GroupCount].Attributes =
            SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_MANDATORY;

        Groups->GroupCount++;

        /* Append the logon type SID */
        switch (LogonType)
        {
            case Interactive:
            case Unlock:
                SrcSid = LsapInteractiveSid;
                break;

            case Network:
                SrcSid = LsapNetworkSid;
                break;

            case Batch:
                SrcSid = LsapBatchSid;
                break;

            case Service:
                SrcSid = LsapServiceSid;
                break;

            default:
                FIXME("LogonType %d is not supported!\n", LogonType);
                return STATUS_NOT_IMPLEMENTED;
        }

        Length = RtlLengthSid(SrcSid);
        Groups->Groups[Groups->GroupCount].Sid = RtlAllocateHeap(RtlGetProcessHeap(),
                                                                 HEAP_ZERO_MEMORY,
                                                                 Length);
        if (Groups->Groups[Groups->GroupCount].Sid == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlCopyMemory(Groups->Groups[Groups->GroupCount].Sid,
                      SrcSid,
                      Length);

        Groups->Groups[Groups->GroupCount].Attributes =
            SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_MANDATORY;

        Groups->GroupCount++;
    }
    else
    {
        FIXME("TokenInformationType %d is not supported!\n", TokenInformationType);
        return STATUS_NOT_IMPLEMENTED;
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
LsapAddLogonSessionSids(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType,
    IN SECURITY_LOGON_TYPE LogonType,
    IN PLUID LogonId)
{
    /* Win11: mint the logon-session SID from the assigned LUID; add LOCAL
       except for untrusted interactive/network LogonUser. Skip either when present. */
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    PTOKEN_GROUPS Groups;
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    SID_IDENTIFIER_AUTHORITY LocalAuthority = {SECURITY_LOCAL_SID_AUTHORITY};
    PSID LogonSid = NULL;
    PSID LocalSid = NULL;
    BOOLEAN HaveLogonSid = FALSE;
    BOOLEAN HaveLocalSid = FALSE;
    BOOLEAN AddLocalSid;
    ULONG Length;
    ULONG Count;
    ULONG i;
    NTSTATUS Status;

    if (TokenInformationType != LsaTokenInformationV1)
        return STATUS_SUCCESS;

    TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;
    if (TokenInfo1->Groups == NULL)
        return STATUS_SUCCESS;

    AddLocalSid = (LogonType != Network &&
                   LogonType != NetworkCleartext);

    Status = RtlAllocateAndInitializeSid(&NtAuthority,
                                         SECURITY_LOGON_IDS_RID_COUNT,
                                         SECURITY_LOGON_IDS_RID,
                                         LogonId->HighPart,
                                         LogonId->LowPart,
                                         SECURITY_NULL_RID,
                                         SECURITY_NULL_RID,
                                         SECURITY_NULL_RID,
                                         SECURITY_NULL_RID,
                                         SECURITY_NULL_RID,
                                         &LogonSid);
    if (!NT_SUCCESS(Status))
        return Status;

    if (AddLocalSid)
    {
        Status = RtlAllocateAndInitializeSid(&LocalAuthority,
                                             1,
                                             SECURITY_LOCAL_RID,
                                             SECURITY_NULL_RID,
                                             SECURITY_NULL_RID,
                                             SECURITY_NULL_RID,
                                             SECURITY_NULL_RID,
                                             SECURITY_NULL_RID,
                                             SECURITY_NULL_RID,
                                             SECURITY_NULL_RID,
                                             &LocalSid);
        if (!NT_SUCCESS(Status))
        {
            RtlFreeSid(LogonSid);
            return Status;
        }
    }

    for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
    {
        if (TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_LOGON_ID)
            HaveLogonSid = TRUE;
        else if (AddLocalSid && RtlEqualSid(TokenInfo1->Groups->Groups[i].Sid, LocalSid))
            HaveLocalSid = TRUE;
    }

    Count = TokenInfo1->Groups->GroupCount +
            (HaveLogonSid ? 0 : 1) + ((AddLocalSid && !HaveLocalSid) ? 1 : 0);
    if (Count == TokenInfo1->Groups->GroupCount)
    {
        RtlFreeSid(LogonSid);
        if (AddLocalSid)
            RtlFreeSid(LocalSid);
        return STATUS_SUCCESS;
    }

    Length = sizeof(TOKEN_GROUPS) + (Count - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);
    Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
    if (Groups == NULL)
    {
        RtlFreeSid(LogonSid);
        if (AddLocalSid)
            RtlFreeSid(LocalSid);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Groups->GroupCount = TokenInfo1->Groups->GroupCount;
    for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
    {
        Groups->Groups[i].Sid = TokenInfo1->Groups->Groups[i].Sid;
        Groups->Groups[i].Attributes = TokenInfo1->Groups->Groups[i].Attributes;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, TokenInfo1->Groups);
    TokenInfo1->Groups = Groups;

    if (!HaveLogonSid)
    {
        Groups->Groups[Groups->GroupCount].Sid = LogonSid;
        Groups->Groups[Groups->GroupCount].Attributes =
            SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_MANDATORY |
            SE_GROUP_LOGON_ID;
        Groups->GroupCount++;
    }
    else
        RtlFreeSid(LogonSid);

    if (AddLocalSid)
    {
        if (!HaveLocalSid)
        {
            Groups->Groups[Groups->GroupCount].Sid = LocalSid;
            Groups->Groups[Groups->GroupCount].Attributes =
                SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_MANDATORY;
            Groups->GroupCount++;
        }
        else
            RtlFreeSid(LocalSid);
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
LsapAppendSidToGroups(
    IN PTOKEN_GROUPS *TokenGroups,
    IN PSID DomainSid,
    IN ULONG RelativeId)
{
    PTOKEN_GROUPS Groups;
    PSID Sid;
    ULONG Length;
    ULONG i;

    Sid = LsapAppendRidToSid(DomainSid, RelativeId);
    if (Sid == NULL)
    {
        ERR("Group SID creation failed!\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (*TokenGroups == NULL)
    {
        Length = sizeof(TOKEN_GROUPS) +
                 (1 - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);

        Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
        if (Groups == NULL)
        {
            ERR("Group buffer allocation failed!\n");
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        Groups->GroupCount = 1;

        Groups->Groups[0].Sid = Sid;
        Groups->Groups[0].Attributes =
            SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_MANDATORY;

        *TokenGroups = Groups;
    }
    else
    {
        for (i = 0; i < (*TokenGroups)->GroupCount; i++)
        {
            if (RtlEqualSid((*TokenGroups)->Groups[i].Sid, Sid))
            {
                RtlFreeHeap(RtlGetProcessHeap(), 0, Sid);
                return STATUS_SUCCESS;
            }
        }

        Length = sizeof(TOKEN_GROUPS) +
                 ((*TokenGroups)->GroupCount + 1 - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);

        Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
        if (Groups == NULL)
        {
            ERR("Group buffer allocation failed!\n");
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        Groups->GroupCount = (*TokenGroups)->GroupCount;

        for (i = 0; i < (*TokenGroups)->GroupCount; i++)
        {
            Groups->Groups[i].Sid = (*TokenGroups)->Groups[i].Sid;
            Groups->Groups[i].Attributes = (*TokenGroups)->Groups[i].Attributes;
        }

        Groups->Groups[Groups->GroupCount].Sid = Sid;
        Groups->Groups[Groups->GroupCount].Attributes =
            SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_MANDATORY;

        Groups->GroupCount++;

        RtlFreeHeap(RtlGetProcessHeap(), 0, *TokenGroups);

        *TokenGroups = Groups;
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
LsapAddSamGroups(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType)
{
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    SAMPR_HANDLE ServerHandle = NULL;
    SAMPR_HANDLE BuiltinDomainHandle = NULL;
    SAMPR_HANDLE AccountDomainHandle = NULL;
    SAMPR_PSID_ARRAY SidArray;
    SAMPR_ULONG_ARRAY BuiltinMembership;
    SAMPR_ULONG_ARRAY AccountMembership;
    ULONG i;
    NTSTATUS Status = STATUS_SUCCESS;

    if (TokenInformationType != LsaTokenInformationV1)
        return STATUS_SUCCESS;

    TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

    SidArray.Count = TokenInfo1->Groups->GroupCount + 1;
    SidArray.Sids = RtlAllocateHeap(RtlGetProcessHeap(),
                                    HEAP_ZERO_MEMORY,
                                    (TokenInfo1->Groups->GroupCount + 1) * sizeof(PRPC_SID));
    if (SidArray.Sids == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    SidArray.Sids[0].SidPointer = TokenInfo1->User.User.Sid;
    for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
        SidArray.Sids[i + 1].SidPointer = TokenInfo1->Groups->Groups[i].Sid;

    BuiltinMembership.Element = NULL;
    AccountMembership.Element = NULL;

    Status = SamIConnect(NULL,
                         &ServerHandle,
                         SAM_SERVER_CONNECT | SAM_SERVER_LOOKUP_DOMAIN,
                         FALSE);
    if (!NT_SUCCESS(Status))
    {
        TRACE("SamIConnect failed (Status %08lx)\n", Status);
        goto done;
    }

    Status = SamrOpenDomain(ServerHandle,
                            DOMAIN_GET_ALIAS_MEMBERSHIP,
                            BuiltinDomainSid,
                            &BuiltinDomainHandle);
    if (!NT_SUCCESS(Status))
    {
        TRACE("SamrOpenDomain failed (Status %08lx)\n", Status);
        goto done;
    }

    Status = SamrOpenDomain(ServerHandle,
                            DOMAIN_GET_ALIAS_MEMBERSHIP,
                            AccountDomainSid,
                            &AccountDomainHandle);
    if (!NT_SUCCESS(Status))
    {
        TRACE("SamrOpenDomain failed (Status %08lx)\n", Status);
        goto done;
    }

    Status = SamrGetAliasMembership(BuiltinDomainHandle,
                                    &SidArray,
                                    &BuiltinMembership);
    if (!NT_SUCCESS(Status))
    {
        TRACE("SamrGetAliasMembership failed (Status %08lx)\n", Status);
        goto done;
    }

    Status = SamrGetAliasMembership(AccountDomainHandle,
                                    &SidArray,
                                    &AccountMembership);
    if (!NT_SUCCESS(Status))
    {
        TRACE("SamrGetAliasMembership failed (Status %08lx)\n", Status);
        goto done;
    }

    TRACE("Builtin Memberships: %lu\n", BuiltinMembership.Count);
    for (i = 0; i < BuiltinMembership.Count; i++)
    {
        TRACE("RID %lu: %lu (0x%lx)\n", i, BuiltinMembership.Element[i], BuiltinMembership.Element[i]);
        Status = LsapAppendSidToGroups(&TokenInfo1->Groups,
                                       BuiltinDomainSid,
                                       BuiltinMembership.Element[i]);
        if (!NT_SUCCESS(Status))
        {
            TRACE("LsapAppendSidToGroups failed (Status %08lx)\n", Status);
            goto done;
        }
    }

    TRACE("Account Memberships: %lu\n", AccountMembership.Count);
    for (i = 0; i < AccountMembership.Count; i++)
    {
        TRACE("RID %lu: %lu (0x%lx)\n", i, AccountMembership.Element[i], AccountMembership.Element[i]);
        Status = LsapAppendSidToGroups(&TokenInfo1->Groups,
                                       AccountDomainSid,
                                       AccountMembership.Element[i]);
        if (!NT_SUCCESS(Status))
        {
            TRACE("LsapAppendSidToGroups failed (Status %08lx)\n", Status);
            goto done;
        }
    }

done:
    RtlFreeHeap(RtlGetProcessHeap(), 0, SidArray.Sids);

    if (AccountMembership.Element != NULL)
        SamIFree_SAMPR_ULONG_ARRAY(&AccountMembership);

    if (BuiltinMembership.Element != NULL)
        SamIFree_SAMPR_ULONG_ARRAY(&BuiltinMembership);

    if (AccountDomainHandle != NULL)
        SamrCloseHandle(&AccountDomainHandle);

    if (BuiltinDomainHandle != NULL)
        SamrCloseHandle(&BuiltinDomainHandle);

    if (ServerHandle != NULL)
        SamrCloseHandle(&ServerHandle);

//    return Status;

    return STATUS_SUCCESS;
}


/* Reads a REG_DWORD policy value; a missing or malformed value yields the default. */
static
ULONG
LsapReadPolicyDword(
    _In_ PCWSTR KeyPath,
    _In_ PCWSTR ValueName,
    _In_ ULONG Default)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName, Value;
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    HANDLE KeyHandle;
    ULONG Length;
    NTSTATUS Status;

    RtlInitUnicodeString(&KeyName, KeyPath);
    RtlInitUnicodeString(&Value, ValueName);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);

    Status = NtOpenKey(&KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
        return Default;

    Status = NtQueryValueKey(KeyHandle,
                             &Value,
                             KeyValuePartialInformation,
                             Info,
                             sizeof(Buffer),
                             &Length);
    NtClose(KeyHandle);

    if (!NT_SUCCESS(Status) ||
        Info->Type != REG_DWORD ||
        Info->DataLength != sizeof(ULONG))
    {
        return Default;
    }

    return *(PULONG)Info->Data;
}


static
BOOLEAN
LsapIntegrityLabelsDisabled(VOID)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Lsa");
    UNICODE_STRING ValueName = RTL_CONSTANT_STRING(L"LiberNtNoIntegrityLabels");
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    HANDLE KeyHandle;
    ULONG Length;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);

    Status = NtOpenKey(&KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
        return FALSE;

    Status = NtQueryValueKey(KeyHandle,
                             &ValueName,
                             KeyValuePartialInformation,
                             Info,
                             sizeof(Buffer),
                             &Length);
    NtClose(KeyHandle);

    if (!NT_SUCCESS(Status) ||
        Info->Type != REG_DWORD ||
        Info->DataLength != sizeof(ULONG))
    {
        return FALSE;
    }

    return (*(PULONG)Info->Data != 0);
}


static
ULONG
LsapGetIntegrityRid(
    IN PLSA_TOKEN_INFORMATION_V1 TokenInfo1)
{
    static SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    PSID UserSid = TokenInfo1->User.User.Sid;
    ULONG i;

    if (RtlIdentifierAuthoritySid(UserSid) != NULL &&
        RtlEqualMemory(RtlIdentifierAuthoritySid(UserSid), &NtAuthority, sizeof(NtAuthority)) &&
        *RtlSubAuthorityCountSid(UserSid) == 1)
    {
        switch (*RtlSubAuthoritySid(UserSid, 0))
        {
            case SECURITY_LOCAL_SYSTEM_RID:
            case SECURITY_LOCAL_SERVICE_RID:
            case SECURITY_NETWORK_SERVICE_RID:
                return SECURITY_MANDATORY_SYSTEM_RID;
        }
    }

    if (TokenInfo1->Groups != NULL)
    {
        for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
        {
            if (RtlEqualSid(TokenInfo1->Groups->Groups[i].Sid, LsapAdministratorsSid) &&
                (TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_ENABLED) &&
                !(TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_USE_FOR_DENY_ONLY))
            {
                return SECURITY_MANDATORY_HIGH_RID;
            }
        }
    }

    return SECURITY_MANDATORY_MEDIUM_RID;
}


static
NTSTATUS
LsapAddIntegrityGroup(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType)
{
    static SID_IDENTIFIER_AUTHORITY MandatoryAuthority = {SECURITY_MANDATORY_LABEL_AUTHORITY};
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    PTOKEN_GROUPS Groups;
    PSID IntegritySid;
    ULONG Count, Length, i;
    NTSTATUS Status;

    if (TokenInformationType != LsaTokenInformationV1)
        return STATUS_SUCCESS;

    TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;
    Count = (TokenInfo1->Groups != NULL) ? TokenInfo1->Groups->GroupCount : 0;

    for (i = 0; i < Count; i++)
    {
        if (TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_INTEGRITY)
            return STATUS_SUCCESS;
    }

    if (LsapIntegrityLabelsDisabled())
        return STATUS_SUCCESS;

    Status = RtlAllocateAndInitializeSid(&MandatoryAuthority,
                                         1,
                                         LsapGetIntegrityRid(TokenInfo1),
                                         0, 0, 0, 0, 0, 0, 0,
                                         &IntegritySid);
    if (!NT_SUCCESS(Status))
        return Status;

    Length = sizeof(TOKEN_GROUPS) + (Count + 1 - ANYSIZE_ARRAY) * sizeof(SID_AND_ATTRIBUTES);
    Groups = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Length);
    if (Groups == NULL)
    {
        RtlFreeSid(IntegritySid);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0; i < Count; i++)
        Groups->Groups[i] = TokenInfo1->Groups->Groups[i];

    Groups->Groups[Count].Sid = IntegritySid;
    Groups->Groups[Count].Attributes = SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED;
    Groups->GroupCount = Count + 1;

    if (TokenInfo1->Groups != NULL)
        RtlFreeHeap(RtlGetProcessHeap(), 0, TokenInfo1->Groups);

    TokenInfo1->Groups = Groups;

    return STATUS_SUCCESS;
}


static
NTSTATUS
LsapSetTokenOwner(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType)
{
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    PSID_AND_ATTRIBUTES OwnerSid = NULL;
    ULONG i, Length;

    if (TokenInformationType == LsaTokenInformationV1)
    {
        TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

        if (TokenInfo1->Owner.Owner != NULL)
            return STATUS_SUCCESS;

        OwnerSid = &TokenInfo1->User.User;
        for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
        {
            if (EqualSid(TokenInfo1->Groups->Groups[i].Sid, LsapAdministratorsSid))
            {
                TokenInfo1->Groups->Groups[i].Attributes |= SE_GROUP_OWNER;
                if (TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_ENABLED)
                    OwnerSid = &TokenInfo1->Groups->Groups[i];
                break;
            }
        }

        Length = RtlLengthSid(OwnerSid->Sid);
        TokenInfo1->Owner.Owner = DispatchTable.AllocateLsaHeap(Length);
        if (TokenInfo1->Owner.Owner == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlCopyMemory(TokenInfo1->Owner.Owner,
                      OwnerSid->Sid,
                      Length);
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
LsapAddTokenDefaultDacl(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType)
{
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    PACL Dacl = NULL;
    PSID LogonSid = NULL;
    ULONG Length, i;

    if (TokenInformationType == LsaTokenInformationV1)
    {
        TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

        if (TokenInfo1->DefaultDacl.DefaultDacl != NULL)
            return STATUS_SUCCESS;

        if (TokenInfo1->Groups != NULL)
        {
            for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
            {
                if ((TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID)
                {
                    LogonSid = TokenInfo1->Groups->Groups[i].Sid;
                    break;
                }
            }
        }

        Length = sizeof(ACL) +
                 (3 * sizeof(ACCESS_ALLOWED_ACE)) +
                 RtlLengthSid(TokenInfo1->Owner.Owner) +
                 RtlLengthSid(LsapLocalSystemSid) +
                 (LogonSid ? RtlLengthSid(LogonSid) : 0);

        Dacl = DispatchTable.AllocateLsaHeap(Length);
        if (Dacl == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlCreateAcl(Dacl, Length, ACL_REVISION);

        RtlAddAccessAllowedAce(Dacl,
                               ACL_REVISION,
                               GENERIC_ALL,
                               TokenInfo1->Owner.Owner);

        /* SID: S-1-5-18 */
        RtlAddAccessAllowedAce(Dacl,
                               ACL_REVISION,
                               GENERIC_ALL,
                               LsapLocalSystemSid);

        if (LogonSid != NULL)
        {
            RtlAddAccessAllowedAce(Dacl,
                                   ACL_REVISION,
                                   GENERIC_READ | GENERIC_EXECUTE,
                                   LogonSid);
        }

        TokenInfo1->DefaultDacl.DefaultDacl = Dacl;
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
LsapAddPrivilegeToTokenPrivileges(PTOKEN_PRIVILEGES *TokenPrivileges,
                                  PLSAPR_LUID_AND_ATTRIBUTES Privilege)
{
    PTOKEN_PRIVILEGES LocalPrivileges;
    ULONG Length, TokenPrivilegeCount, i;
    NTSTATUS Status = STATUS_SUCCESS;

    if (*TokenPrivileges == NULL)
    {
        Length = sizeof(TOKEN_PRIVILEGES) +
                 (1 - ANYSIZE_ARRAY) * sizeof(LUID_AND_ATTRIBUTES);
        LocalPrivileges = RtlAllocateHeap(RtlGetProcessHeap(),
                                          0,
                                          Length);
        if (LocalPrivileges == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        LocalPrivileges->PrivilegeCount = 1;
        LocalPrivileges->Privileges[0].Luid = Privilege->Luid;
        LocalPrivileges->Privileges[0].Attributes = Privilege->Attributes;
    }
    else
    {
        TokenPrivilegeCount = (*TokenPrivileges)->PrivilegeCount;

        for (i = 0; i < TokenPrivilegeCount; i++)
        {
            if (RtlEqualLuid(&(*TokenPrivileges)->Privileges[i].Luid, &Privilege->Luid))
                return STATUS_SUCCESS;
        }

        Length = sizeof(TOKEN_PRIVILEGES) +
                 (TokenPrivilegeCount + 1 - ANYSIZE_ARRAY) * sizeof(LUID_AND_ATTRIBUTES);
        LocalPrivileges = RtlAllocateHeap(RtlGetProcessHeap(),
                                          0,
                                          Length);
        if (LocalPrivileges == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        LocalPrivileges->PrivilegeCount = TokenPrivilegeCount + 1;
        for (i = 0; i < TokenPrivilegeCount; i++)
        {
            LocalPrivileges->Privileges[i].Luid = (*TokenPrivileges)->Privileges[i].Luid;
            LocalPrivileges->Privileges[i].Attributes = (*TokenPrivileges)->Privileges[i].Attributes;
        }

        LocalPrivileges->Privileges[TokenPrivilegeCount].Luid = Privilege->Luid;
        LocalPrivileges->Privileges[TokenPrivilegeCount].Attributes = Privilege->Attributes;

        RtlFreeHeap(RtlGetProcessHeap(), 0, *TokenPrivileges);
    }

    *TokenPrivileges = LocalPrivileges;

    return Status;
}

static
NTSTATUS
LsapSetPrivileges(
    IN PVOID TokenInformation,
    IN LSA_TOKEN_INFORMATION_TYPE TokenInformationType)
{
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1;
    LSAPR_HANDLE PolicyHandle = NULL;
    LSAPR_HANDLE AccountHandle = NULL;
    PLSAPR_PRIVILEGE_SET Privileges = NULL;
    ULONG i, j;
    NTSTATUS Status;

    if (TokenInformationType == LsaTokenInformationV1)
    {
        TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

        Status = LsarOpenPolicy(NULL,
                                NULL,
                                0,
                                &PolicyHandle);
        if (!NT_SUCCESS(Status))
            return Status;

        for (i = 0; i <= TokenInfo1->Groups->GroupCount; i++)
        {
            Status = LsarOpenAccount(PolicyHandle,
                                     (i < TokenInfo1->Groups->GroupCount) ?
                                         TokenInfo1->Groups->Groups[i].Sid :
                                         TokenInfo1->User.User.Sid,
                                     ACCOUNT_VIEW,
                                     &AccountHandle);
            if (!NT_SUCCESS(Status))
                continue;

            Status = LsarEnumeratePrivilegesAccount(AccountHandle,
                                                    &Privileges);
            if (NT_SUCCESS(Status))
            {
                for (j = 0; j < Privileges->PrivilegeCount; j++)
                {
                    Status = LsapAddPrivilegeToTokenPrivileges(&TokenInfo1->Privileges,
                                                               &(Privileges->Privilege[j]));
                    if (!NT_SUCCESS(Status))
                    {
                        /* We failed, clean everything and return */
                        LsaIFree_LSAPR_PRIVILEGE_SET(Privileges);
                        LsarClose(&AccountHandle);
                        LsarClose(&PolicyHandle);

                        return Status;
                    }
                }

                LsaIFree_LSAPR_PRIVILEGE_SET(Privileges);
                Privileges = NULL;
            }

            LsarClose(&AccountHandle);
        }

        LsarClose(&PolicyHandle);

        if (TokenInfo1->Privileges != NULL)
        {
            for (i = 0; i < TokenInfo1->Privileges->PrivilegeCount; i++)
            {
                if (RtlEqualLuid(&TokenInfo1->Privileges->Privileges[i].Luid, &SeChangeNotifyPrivilege) ||
                    RtlEqualLuid(&TokenInfo1->Privileges->Privileges[i].Luid, &SeCreateGlobalPrivilege) ||
                    RtlEqualLuid(&TokenInfo1->Privileges->Privileges[i].Luid, &SeImpersonatePrivilege))
                {
                    TokenInfo1->Privileges->Privileges[i].Attributes |= SE_PRIVILEGE_ENABLED | SE_PRIVILEGE_ENABLED_BY_DEFAULT;
                }
            }
        }
    }

    return STATUS_SUCCESS;
}


#define LSAP_UAC_POLICY_KEY L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System"
#define LSAP_SESSION_MANAGER_KEY L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Session Manager"

/* EnableLUA as this boot started (smss records it); a policy change waits for a restart, as on Windows */
static
ULONG
LsapUacOnThisBoot(VOID)
{
    ULONG Value = LsapReadPolicyDword(LSAP_SESSION_MANAGER_KEY, L"EnableLUABoot", MAXULONG);

    return Value != MAXULONG ? Value : LsapReadPolicyDword(LSAP_UAC_POLICY_KEY, L"EnableLUA", 1);
}

/* The one predicate behind High integrity, the split and TokenElevation: the kernel's
 * answer on the unfiltered token (an enabled administrator-class group or an elevating
 * privilege), so LSA and the kernel cannot drift apart. */
static
BOOLEAN
LsapTokenIsElevated(
    _In_ HANDLE TokenHandle)
{
    TOKEN_ELEVATION Elevation = {0};
    ULONG Length;
    NTSTATUS Status;

    Status = NtQueryInformationToken(TokenHandle,
                                     TokenElevation,
                                     &Elevation,
                                     sizeof(Elevation),
                                     &Length);
    return NT_SUCCESS(Status) && Elevation.TokenIsElevated != 0;
}

/* The privileges that elevate an account on their own. Windows counts them for a logon
 * that is split and for a service logon, not for an unsplit interactive, batch or network
 * one; the LSA, which knows the type and the policy, decides and marks the token. */
static
BOOLEAN
LsapHoldsElevatingPrivilege(
    _In_opt_ PTOKEN_PRIVILEGES Privileges)
{
    ULONG i;

    if (Privileges == NULL)
        return FALSE;
    for (i = 0; i < Privileges->PrivilegeCount; i++)
    {
        if (Privileges->Privileges[i].Luid.HighPart != 0)
            continue;
        switch (Privileges->Privileges[i].Luid.LowPart)
        {
            case SE_CREATE_TOKEN_PRIVILEGE:
            case SE_TCB_PRIVILEGE:
            case SE_TAKE_OWNERSHIP_PRIVILEGE:
            case SE_BACKUP_PRIVILEGE:
            case SE_RESTORE_PRIVILEGE:
            case SE_DEBUG_PRIVILEGE:
            case SE_IMPERSONATE_PRIVILEGE:
            case SE_RELABEL_PRIVILEGE:
            case SE_LOAD_DRIVER_PRIVILEGE:
                return TRUE;
            default:
                break;
        }
    }
    return FALSE;
}

/* What TokenElevation reports besides the administrator-class groups: the LSA's verdict */
static
NTSTATUS
LsapMarkElevatedLogon(
    _In_ HANDLE TokenHandle)
{
    ULONG ElevatedLogon = 1;

    return NtSetInformationToken(TokenHandle, TokenOrosiElevatedLogon, &ElevatedLogon, sizeof(ElevatedLogon));
}

/* An elevated account runs at High, as Windows labels it: raise the token already
 * created and the label in TokenInfo1, which the full half of a pair is created from. */
static
NTSTATUS
LsapRaiseIntegrityToHigh(
    _In_ HANDLE TokenHandle,
    _In_ PLSA_TOKEN_INFORMATION_V1 TokenInfo1)
{
    static SID_IDENTIFIER_AUTHORITY MandatoryAuthority = {SECURITY_MANDATORY_LABEL_AUTHORITY};
    TOKEN_MANDATORY_LABEL Label;
    PSID HighSid = NULL;
    ULONG i;
    NTSTATUS Status;

    Status = RtlAllocateAndInitializeSid(&MandatoryAuthority,
                                         1,
                                         SECURITY_MANDATORY_HIGH_RID,
                                         0, 0, 0, 0, 0, 0, 0,
                                         &HighSid);
    if (!NT_SUCCESS(Status))
        return Status;

    Label.Label.Sid = HighSid;
    Label.Label.Attributes = SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED;
    Status = NtSetInformationToken(TokenHandle, TokenIntegrityLevel, &Label, sizeof(Label));
    if (!NT_SUCCESS(Status))
    {
        RtlFreeSid(HighSid);
        /* no label at all: integrity labels are disabled on this system */
        return (Status == STATUS_NOT_FOUND) ? STATUS_SUCCESS : Status;
    }

    for (i = 0; TokenInfo1->Groups != NULL && i < TokenInfo1->Groups->GroupCount; i++)
    {
        if (TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_INTEGRITY)
        {
            RtlFreeSid(TokenInfo1->Groups->Groups[i].Sid);
            TokenInfo1->Groups->Groups[i].Sid = HighSid;
            return STATUS_SUCCESS;
        }
    }

    RtlFreeSid(HighSid);
    return STATUS_SUCCESS;
}

/* An interactive logon of an elevated account gets a filtered token when LUA is on;
 * the built-in Administrator only when the policy asks for it. */
static
BOOLEAN
LsapIsSplitLogon(
    _In_ SECURITY_LOGON_TYPE LogonType,
    _In_ PLSA_TOKEN_INFORMATION_V1 TokenInfo1)
{
    PSID UserSid = TokenInfo1->User.User.Sid;
    ULONG Count;

    if (LogonType != Interactive &&
        LogonType != RemoteInteractive &&
        LogonType != CachedInteractive &&
        LogonType != Unlock)
    {
        return FALSE;
    }

    if (LsapUacOnThisBoot() == 0)
        return FALSE;

    /* the system accounts are never split, whatever they hold */
    if (LsapGetIntegrityRid(TokenInfo1) == SECURITY_MANDATORY_SYSTEM_RID)
        return FALSE;

    Count = *RtlSubAuthorityCountSid(UserSid);
    if (Count > 0 &&
        *RtlSubAuthoritySid(UserSid, Count - 1) == DOMAIN_USER_RID_ADMIN &&
        LsapReadPolicyDword(LSAP_UAC_POLICY_KEY, L"FilterAdministratorToken", 0) == 0)
    {
        return FALSE;
    }

    return TRUE;
}

/* UAC virtualization is offered to an interactive logon that runs limited (a split
 * administrator's filtered half or a standard user) while both policies are on. */
static
BOOLEAN
LsapIsVirtualizationEligible(
    _In_ SECURITY_LOGON_TYPE LogonType,
    _In_ PLSA_TOKEN_INFORMATION_V1 TokenInfo1,
    _In_ BOOLEAN SplitLogon,
    _In_ BOOLEAN Elevated)
{
    if (LogonType != Interactive &&
        LogonType != RemoteInteractive &&
        LogonType != CachedInteractive &&
        LogonType != Unlock)
    {
        return FALSE;
    }

    /* an elevated logon left unsplit (the built-in Administrator) runs with its full token */
    if (Elevated && !SplitLogon)
        return FALSE;

    if (LsapGetIntegrityRid(TokenInfo1) >= SECURITY_MANDATORY_HIGH_RID && !SplitLogon)
        return FALSE;

    return LsapUacOnThisBoot() != 0 &&
           LsapReadPolicyDword(LSAP_UAC_POLICY_KEY, L"EnableVirtualization", 1) != 0;
}

/* The filtered token must not inherit a default DACL that rests on Administrators,
 * which only denies inside it: the user and the system own what it creates, the
 * logon session may read and execute. */
static
NTSTATUS
LsapSetLimitedDefaultDacl(
    _In_ HANDLE TokenHandle,
    _In_ PLSA_TOKEN_INFORMATION_V1 TokenInfo1)
{
    PSID UserSid = TokenInfo1->User.User.Sid;
    PSID LogonSid = NULL;
    TOKEN_DEFAULT_DACL DefaultDacl;
    PACL Dacl;
    ULONG Size, i;
    NTSTATUS Status;

    if (TokenInfo1->Groups != NULL)
    {
        for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
        {
            if ((TokenInfo1->Groups->Groups[i].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID)
            {
                LogonSid = TokenInfo1->Groups->Groups[i].Sid;
                break;
            }
        }
    }

    Size = sizeof(ACL) +
           2 * sizeof(ACCESS_ALLOWED_ACE) + RtlLengthSid(UserSid) + RtlLengthSid(LsapLocalSystemSid);
    if (LogonSid != NULL)
        Size += sizeof(ACCESS_ALLOWED_ACE) + RtlLengthSid(LogonSid);

    Dacl = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (Dacl == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = RtlCreateAcl(Dacl, Size, ACL_REVISION);
    if (NT_SUCCESS(Status))
        Status = RtlAddAccessAllowedAce(Dacl, ACL_REVISION, GENERIC_ALL, UserSid);
    if (NT_SUCCESS(Status))
        Status = RtlAddAccessAllowedAce(Dacl, ACL_REVISION, GENERIC_ALL, LsapLocalSystemSid);
    if (NT_SUCCESS(Status) && LogonSid != NULL)
        Status = RtlAddAccessAllowedAce(Dacl, ACL_REVISION, GENERIC_READ | GENERIC_EXECUTE, LogonSid);
    if (NT_SUCCESS(Status))
    {
        DefaultDacl.DefaultDacl = Dacl;
        Status = NtSetInformationToken(TokenHandle, TokenDefaultDacl, &DefaultDacl, sizeof(DefaultDacl));
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, Dacl);
    return Status;
}

/* Record the caller's logon session as the token origin, so a caller in that session may
   impersonate the token without SeImpersonatePrivilege (Windows LsaLogonUser does the same). */
static
VOID
LsapSetTokenOrigin(
    _In_ HANDLE TokenHandle,
    _In_ PLUID OriginLogonId)
{
    TOKEN_ORIGIN Origin;
    NTSTATUS Status;

    if (OriginLogonId->LowPart == 0 && OriginLogonId->HighPart == 0)
        return;
    Origin.OriginatingLogonSession = *OriginLogonId;
    Status = NtSetInformationToken(TokenHandle, TokenOrigin, &Origin, sizeof(Origin));
    if (!NT_SUCCESS(Status))
        ERR("Setting the token origin failed (Status 0x%08lx)\n", Status);
}

/* Builds the UAC pair of a logon: the filtered token takes the full one's place in
 * the logon session, the elevated token gets a logon session of its own and is
 * reachable only through the link. LSA keeps no handle on it afterwards. */
static
NTSTATUS
LsapCreateLinkedTokens(
    _Inout_ PHANDLE TokenHandle,
    _Out_ PLUID ElevatedLogonId,
    _In_ PLSA_TOKEN_INFORMATION_V1 TokenInfo1,
    _In_ PTOKEN_SOURCE TokenSource,
    _In_ PLUID OriginLogonId)
{
    TOKEN_PRIVILEGES NoPrivileges = {0};
    OBJECT_ATTRIBUTES ObjectAttributes;
    SECURITY_QUALITY_OF_SERVICE Qos;
    PSECURITY_DESCRIPTOR TokenSd = NULL;
    ULONG TokenSdSize;
    TOKEN_LINKED_TOKEN Linked;
    HANDLE LimitedToken = NULL;
    HANDLE ElevatedToken = NULL;
    NTSTATUS Status;

    RtlZeroMemory(ElevatedLogonId, sizeof(LUID));

    Status = NtFilterToken(*TokenHandle, LUA_TOKEN, NULL, NULL, NULL, &LimitedToken);
    if (!NT_SUCCESS(Status))
    {
        ERR("NtFilterToken(LUA_TOKEN) failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    Status = LsapSetLimitedDefaultDacl(LimitedToken, TokenInfo1);
    if (!NT_SUCCESS(Status))
    {
        ERR("Setting the limited token's default DACL failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    /* The elevated token lives in a logon session of its own */
    Status = NtAllocateLocallyUniqueId(ElevatedLogonId);
    if (!NT_SUCCESS(Status))
        goto done;

    Status = LsapCreateLogonSession(ElevatedLogonId);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapCreateLogonSession(elevated) failed (Status 0x%08lx)\n", Status);
        RtlZeroMemory(ElevatedLogonId, sizeof(LUID));
        goto done;
    }

    if (!NT_SUCCESS(LsapCreateTokenSd(&TokenInfo1->User, &TokenSd, &TokenSdSize)))
        TokenSd = NULL;

    Qos.Length = sizeof(SECURITY_QUALITY_OF_SERVICE);
    Qos.ImpersonationLevel = SecurityImpersonation;
    Qos.ContextTrackingMode = SECURITY_DYNAMIC_TRACKING;
    Qos.EffectiveOnly = FALSE;

    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, TokenSd);
    ObjectAttributes.SecurityQualityOfService = &Qos;

    Status = NtCreateToken(&ElevatedToken,
                           TOKEN_ALL_ACCESS,
                           &ObjectAttributes,
                           TokenPrimary,
                           ElevatedLogonId,
                           &TokenInfo1->ExpirationTime,
                           &TokenInfo1->User,
                           TokenInfo1->Groups,
                           TokenInfo1->Privileges ? TokenInfo1->Privileges : &NoPrivileges,
                           &TokenInfo1->Owner,
                           &TokenInfo1->PrimaryGroup,
                           &TokenInfo1->DefaultDacl,
                           TokenSource);
    RtlFreeHeap(RtlGetProcessHeap(), 0, TokenSd);
    if (!NT_SUCCESS(Status))
    {
        ERR("NtCreateToken(elevated) failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    LsapSetTokenOrigin(ElevatedToken, OriginLogonId);

    /* a pair exists only for a logon judged elevated: the full half reports it */
    Status = LsapMarkElevatedLogon(ElevatedToken);
    if (!NT_SUCCESS(Status))
    {
        ERR("Marking the elevated half failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Linked.LinkedToken = ElevatedToken;
    Status = NtSetInformationToken(LimitedToken, TokenLinkedToken, &Linked, sizeof(Linked));
    if (!NT_SUCCESS(Status))
    {
        ERR("Linking the UAC pair failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    /* From here on the limited token's session keeps the elevated token alive */
    NtClose(ElevatedToken);
    NtClose(*TokenHandle);
    *TokenHandle = LimitedToken;
    return STATUS_SUCCESS;

done:
    if (ElevatedToken != NULL)
        NtClose(ElevatedToken);
    if (ElevatedLogonId->LowPart != 0 || ElevatedLogonId->HighPart != 0)
    {
        LsapDeleteLogonSession(ElevatedLogonId);
        RtlZeroMemory(ElevatedLogonId, sizeof(LUID));
    }
    NtClose(LimitedToken);
    return Status;
}


/* The logon fails closed when the elevation split cannot be built; this leaves the
   event the owner reads afterwards. It runs on a worker so a stuck event log
   service cannot hold up the logon that is already failing. */
typedef struct _LSAP_UAC_EVENT
{
    WCHAR Text[320];
} LSAP_UAC_EVENT, *PLSAP_UAC_EVENT;

static DWORD WINAPI
LsapReportUacFailureThread(
    _In_ PVOID Context)
{
    PLSAP_UAC_EVENT Event = Context;
    PCWSTR Strings[1] = { Event->Text };
    HANDLE Source;

    Source = RegisterEventSourceW(NULL, L"LsaSrv");
    if (Source != NULL)
    {
        /* Event 6200: the UAC token split failed and the logon was denied. */
        ReportEventW(Source, EVENTLOG_ERROR_TYPE, 0, 6200, NULL, 1, 0, Strings, NULL);
        DeregisterEventSource(Source);
    }
    else
    {
        ERR("LsaSrv event source unavailable (%lu)\n", GetLastError());
    }

    LsapFreeHeap(Event);
    return 0;
}

/* One event per stage per minute; the next one reports how many were held back. */
#define LSAP_UAC_EVENT_STAGES       3
#define LSAP_UAC_EVENT_INTERVAL_MS  60000

static volatile LONG LsapUacEventLastTick[LSAP_UAC_EVENT_STAGES];
static volatile LONG LsapUacEventHeld[LSAP_UAC_EVENT_STAGES];

static VOID
LsapReportUacFailure(
    _In_ ULONG StageIndex,
    _In_ PCWSTR Stage,
    _In_ NTSTATUS Status,
    _In_opt_ PUNICODE_STRING AccountName,
    _In_ SECURITY_LOGON_TYPE LogonType)
{
    PLSAP_UAC_EVENT Event;
    WCHAR Name[64] = L"-";
    LONG Now = (LONG)GetTickCount();
    LONG Last = LsapUacEventLastTick[StageIndex];
    LONG Held;

    if (Last != 0 && (ULONG)(Now - Last) < LSAP_UAC_EVENT_INTERVAL_MS)
    {
        InterlockedIncrement(&LsapUacEventHeld[StageIndex]);
        return;
    }
    InterlockedExchange(&LsapUacEventLastTick[StageIndex], Now ? Now : 1);

    Event = LsapAllocateHeap(sizeof(*Event));
    if (Event == NULL)
        return;

    if (AccountName != NULL && AccountName->Buffer != NULL && AccountName->Length != 0)
    {
        ULONG Chars = min(AccountName->Length / sizeof(WCHAR), RTL_NUMBER_OF(Name) - 1);

        RtlCopyMemory(Name, AccountName->Buffer, Chars * sizeof(WCHAR));
        Name[Chars] = UNICODE_NULL;
    }

    Held = InterlockedExchange(&LsapUacEventHeld[StageIndex], 0);
    swprintf(Event->Text, RTL_NUMBER_OF(Event->Text),
             L"The logon was denied because the elevation token split failed (%ls). "
             L"Account: %ls. Logon type: %lu. Status: 0x%08lX. "
             L"The user was not given a full token. Set EnableLUA to 0 to recover. "
             L"Similar failures held back in the last minute: %ld.",
             Stage, Name, (ULONG)LogonType, (ULONG)Status, Held);

    if (!QueueUserWorkItem(LsapReportUacFailureThread, Event, WT_EXECUTELONGFUNCTION))
        LsapFreeHeap(Event);
}


NTSTATUS
LsapLogonUser(PLSA_API_MSG RequestMsg,
              PLSAP_LOGON_CONTEXT LogonContext)
{
    LSAP_CLIENT_CALL Call;
    PAUTH_PACKAGE Package;
    OBJECT_ATTRIBUTES ObjectAttributes;
    SECURITY_QUALITY_OF_SERVICE Qos;
    LSA_TOKEN_INFORMATION_TYPE TokenInformationType;
    PVOID TokenInformation = NULL;
    PLSA_TOKEN_INFORMATION_NULL TokenInfo0 = NULL;
    PLSA_TOKEN_INFORMATION_V1 TokenInfo1 = NULL;
    PUNICODE_STRING AccountName = NULL;
    PUNICODE_STRING AuthenticatingAuthority = NULL;
    PUNICODE_STRING MachineName = NULL;
    PVOID LocalAuthInfo = NULL;
    PTOKEN_GROUPS LocalGroups = NULL;
    HANDLE TokenHandle = NULL;
    ULONG i;
    ULONG PackageId;
    SECURITY_LOGON_TYPE LogonType;
    LUID ElevatedLogonId = {0, 0};
    LUID OriginLogonId = {0, 0};
    BOOLEAN SplitLogon = FALSE, Elevated = FALSE;
    NTSTATUS Status;

    PUNICODE_STRING UserName = NULL;
    PUNICODE_STRING LogonDomainName = NULL;
    UNICODE_STRING Wow64UserName;
    UNICODE_STRING Wow64DomainName;
    PROCESS_SESSION_INFORMATION ClientSession;
//    UNICODE_STRING LogonServer;


    TRACE("LsapLogonUser(%p %p)\n", RequestMsg, LogonContext);

    PackageId = RequestMsg->LogonUser.Request.AuthenticationPackage;
    LogonType = RequestMsg->LogonUser.Request.LogonType;

    /* Get the right authentication package */
    Package = LsapGetAuthenticationPackage(PackageId);
    if (Package == NULL)
    {
        ERR("LsapGetAuthenticationPackage() failed to find a package\n");
        return STATUS_NO_SUCH_PACKAGE;
    }

    if (RequestMsg->LogonUser.Request.AuthenticationInformationLength > 0)
    {
        /* Allocate the local authentication info buffer */
        LocalAuthInfo = RtlAllocateHeap(RtlGetProcessHeap(),
                                        HEAP_ZERO_MEMORY,
                                        RequestMsg->LogonUser.Request.AuthenticationInformationLength);
        if (LocalAuthInfo == NULL)
        {
            ERR("RtlAllocateHeap() failed\n");
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        /* Read the authentication info from the callers address space */
        Status = NtReadVirtualMemory(LogonContext->ClientProcessHandle,
                                     RequestMsg->LogonUser.Request.AuthenticationInformation,
                                     LocalAuthInfo,
                                     RequestMsg->LogonUser.Request.AuthenticationInformationLength,
                                     NULL);
        if (!NT_SUCCESS(Status))
        {
            ERR("NtReadVirtualMemory() failed (Status 0x%08lx)\n", Status);
            RtlFreeHeap(RtlGetProcessHeap(), 0, LocalAuthInfo);
            return Status;
        }
    }

    if (RequestMsg->LogonUser.Request.LocalGroupsCount > 0)
    {
        /* Only a TCB holder may choose the groups of a new token - via a
           trusted connection or the client process privilege; for anyone
           else this would be a privilege escalation. */
        if (!LogonContext->TrustedCaller &&
            !LsapIsTrustedClient(LogonContext->ClientProcessHandle))
        {
            Status = STATUS_PRIVILEGE_NOT_HELD;
            goto done;
        }

        Status = LsapCopyLocalGroups(LogonContext,
                                     RequestMsg->LogonUser.Request.LocalGroups,
                                     RequestMsg->LogonUser.Request.LocalGroupsCount,
                                     &LocalGroups);
        if (!NT_SUCCESS(Status))
        {
            ERR("LsapCopyLocalGroups failed (Status 0x%08lx)\n", Status);
            goto done;
        }

        TRACE("GroupCount: %lu\n", LocalGroups->GroupCount);
    }

    Call.LogonContext = LogonContext;
    Call.Message = &RequestMsg->h;
    LsapSetClientContext(&Call);

    if (Package->LsaApLogonUserEx2 != NULL)
    {
        Status = Package->LsaApLogonUserEx2((PLSA_CLIENT_REQUEST)LogonContext,
                                            RequestMsg->LogonUser.Request.LogonType,
                                            LocalAuthInfo,
                                            RequestMsg->LogonUser.Request.AuthenticationInformation,
                                            RequestMsg->LogonUser.Request.AuthenticationInformationLength,
                                            &RequestMsg->LogonUser.Reply.ProfileBuffer,
                                            &RequestMsg->LogonUser.Reply.ProfileBufferLength,
                                            &RequestMsg->LogonUser.Reply.LogonId,
                                            &RequestMsg->LogonUser.Reply.SubStatus,
                                            &TokenInformationType,
                                            &TokenInformation,
                                            &AccountName,
                                            &AuthenticatingAuthority,
                                            &MachineName,
                                            NULL,  /* FIXME: PSECPKG_PRIMARY_CRED PrimaryCredentials */
                                            NULL); /* FIXME: PSECPKG_SUPPLEMENTAL_CRED_ARRAY *SupplementalCredentials */
    }
    else if (Package->LsaApLogonUserEx != NULL)
    {
        Status = Package->LsaApLogonUserEx((PLSA_CLIENT_REQUEST)LogonContext,
                                           RequestMsg->LogonUser.Request.LogonType,
                                           LocalAuthInfo,
                                           RequestMsg->LogonUser.Request.AuthenticationInformation,
                                           RequestMsg->LogonUser.Request.AuthenticationInformationLength,
                                           &RequestMsg->LogonUser.Reply.ProfileBuffer,
                                           &RequestMsg->LogonUser.Reply.ProfileBufferLength,
                                           &RequestMsg->LogonUser.Reply.LogonId,
                                           &RequestMsg->LogonUser.Reply.SubStatus,
                                           &TokenInformationType,
                                           &TokenInformation,
                                           &AccountName,
                                           &AuthenticatingAuthority,
                                           &MachineName);
    }
    else
    {
        Status = Package->LsaApLogonUser((PLSA_CLIENT_REQUEST)LogonContext,
                                         RequestMsg->LogonUser.Request.LogonType,
                                         LocalAuthInfo,
                                         RequestMsg->LogonUser.Request.AuthenticationInformation,
                                         RequestMsg->LogonUser.Request.AuthenticationInformationLength,
                                         &RequestMsg->LogonUser.Reply.ProfileBuffer,
                                         &RequestMsg->LogonUser.Reply.ProfileBufferLength,
                                         &RequestMsg->LogonUser.Reply.LogonId,
                                         &RequestMsg->LogonUser.Reply.SubStatus,
                                         &TokenInformationType,
                                         &TokenInformation,
                                         &AccountName,
                                         &AuthenticatingAuthority);
    }

    LsapSetClientContext(NULL);

    if (!NT_SUCCESS(Status))
    {
        ERR("LsaApLogonUser/Ex/2 failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    if (LocalGroups != NULL && LocalGroups->GroupCount > 0)
    {
        /* Add local groups to the token information */
        Status = LsapAddLocalGroups(TokenInformation,
                                    TokenInformationType,
                                    LocalGroups);
        if (!NT_SUCCESS(Status))
        {
            ERR("LsapAddLocalGroupsToTokenInfo() failed (Status 0x%08lx)\n", Status);
            goto done;
        }
    }

    Status = LsapAddDefaultGroups(TokenInformation,
                                  TokenInformationType,
                                  LogonType);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapAddDefaultGroups() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Status = LsapAddLogonSessionSids(TokenInformation,
                                     TokenInformationType,
                                     LogonType,
                                     &RequestMsg->LogonUser.Reply.LogonId);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapAddLogonSessionSids() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Status = LsapAddSamGroups(TokenInformation,
                              TokenInformationType);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapAddSamGroups() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Status = LsapAddIntegrityGroup(TokenInformation,
                                   TokenInformationType);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapAddIntegrityGroup() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Status = LsapSetTokenOwner(TokenInformation,
                               TokenInformationType);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapSetTokenOwner() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Status = LsapAddTokenDefaultDacl(TokenInformation,
                                     TokenInformationType);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapAddTokenDefaultDacl() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    Status = LsapSetPrivileges(TokenInformation,
                               TokenInformationType);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapSetPrivileges() failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    if (TokenInformationType == LsaTokenInformationNull)
    {
        TOKEN_USER TokenUser;
        TOKEN_PRIMARY_GROUP TokenPrimaryGroup;
        TOKEN_GROUPS NoGroups = {0};
        TOKEN_PRIVILEGES NoPrivileges = {0};

        TokenInfo0 = (PLSA_TOKEN_INFORMATION_NULL)TokenInformation;

        TokenUser.User.Sid = LsapWorldSid;
        TokenUser.User.Attributes = 0;
        TokenPrimaryGroup.PrimaryGroup = LsapWorldSid;

        Qos.Length = sizeof(SECURITY_QUALITY_OF_SERVICE);
        Qos.ImpersonationLevel = SecurityImpersonation;
        Qos.ContextTrackingMode = SECURITY_STATIC_TRACKING;
        Qos.EffectiveOnly = TRUE;

        ObjectAttributes.Length = sizeof(OBJECT_ATTRIBUTES);
        ObjectAttributes.RootDirectory = NULL;
        ObjectAttributes.ObjectName = NULL;
        ObjectAttributes.Attributes = 0;
        ObjectAttributes.SecurityDescriptor = NULL;
        ObjectAttributes.SecurityQualityOfService = &Qos;

        /* Create the logon token */
        Status = NtCreateToken(&TokenHandle,
                               TOKEN_ALL_ACCESS,
                               &ObjectAttributes,
                               TokenImpersonation,
                               &RequestMsg->LogonUser.Reply.LogonId,
                               &TokenInfo0->ExpirationTime,
                               &TokenUser,
                               &NoGroups,
                               &NoPrivileges,
                               NULL,
                               &TokenPrimaryGroup,
                               NULL,
                               &RequestMsg->LogonUser.Request.SourceContext);
    }
    else if (TokenInformationType == LsaTokenInformationV1)
    {
        TOKEN_PRIVILEGES NoPrivileges = {0};
        PSECURITY_DESCRIPTOR TokenSd;
        ULONG TokenSdSize;

        TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

        /* Set up a security descriptor for token object itself */
        Status = LsapCreateTokenSd(&TokenInfo1->User, &TokenSd, &TokenSdSize);
        if (!NT_SUCCESS(Status))
        {
            TokenSd = NULL;
        }

        Qos.Length = sizeof(SECURITY_QUALITY_OF_SERVICE);
        Qos.ImpersonationLevel = SecurityImpersonation;
        Qos.ContextTrackingMode = SECURITY_DYNAMIC_TRACKING;
        Qos.EffectiveOnly = FALSE;

        ObjectAttributes.Length = sizeof(OBJECT_ATTRIBUTES);
        ObjectAttributes.RootDirectory = NULL;
        ObjectAttributes.ObjectName = NULL;
        ObjectAttributes.Attributes = 0;
        ObjectAttributes.SecurityDescriptor = TokenSd;
        ObjectAttributes.SecurityQualityOfService = &Qos;

        /* Create the logon token */
        Status = NtCreateToken(&TokenHandle,
                               TOKEN_ALL_ACCESS,
                               &ObjectAttributes,
                               (LogonType == Network) ? TokenImpersonation : TokenPrimary,
                               &RequestMsg->LogonUser.Reply.LogonId,
                               &TokenInfo1->ExpirationTime,
                               &TokenInfo1->User,
                               TokenInfo1->Groups,
                               TokenInfo1->Privileges ? TokenInfo1->Privileges : &NoPrivileges,
                               &TokenInfo1->Owner,
                               &TokenInfo1->PrimaryGroup,
                               &TokenInfo1->DefaultDacl,
                               &RequestMsg->LogonUser.Request.SourceContext);

        /* Free the allocated security descriptor */
        RtlFreeHeap(RtlGetProcessHeap(), 0, TokenSd);

        if (!NT_SUCCESS(Status))
        {
            ERR("NtCreateToken failed (Status 0x%08lx)\n", Status);
            goto done;
        }
    }
    else
    {
        FIXME("TokenInformationType %d is not supported!\n", TokenInformationType);
        Status = STATUS_NOT_IMPLEMENTED;
        goto done;
    }

    /* The origin is the caller's effective logon session (its thread token when it
       impersonates, as on Windows); the filtered half inherits it */
    {
        HANDLE ClientToken;
        TOKEN_STATISTICS ClientStats;
        SECPKG_CLIENT_INFO Caller;
        ULONG StatsLength;

        RtlZeroMemory(&Caller, sizeof(Caller));
        if (NT_SUCCESS(NtOpenProcessToken(LogonContext->ClientProcessHandle, TOKEN_QUERY, &ClientToken)))
        {
            if (NT_SUCCESS(NtQueryInformationToken(ClientToken, TokenStatistics, &ClientStats,
                                                   sizeof(ClientStats), &StatsLength)))
                Caller.LogonId = ClientStats.AuthenticationId;
            NtClose(ClientToken);
        }
        LsapQueryCaller(&RequestMsg->h, &Caller);
        OriginLogonId = Caller.LogonId;
        LsapSetTokenOrigin(TokenHandle, &OriginLogonId);
    }

    /* An administrator-class group elevates the logon whatever the policy says. A privilege
       alone elevates a logon that is split for it and a service logon (Windows answers 1 for
       a service account holding only SeImpersonate, at both policies), not an unsplit
       interactive, batch or network logon, which Windows leaves at Medium. The kernel
       answers for the groups here (nothing is marked yet, so TokenElevation is the group
       half); the LSA adds the privilege half and marks the token with its verdict. */
    if (TokenInformationType == LsaTokenInformationV1)
    {
        SplitLogon = LsapIsSplitLogon(LogonType, TokenInfo1);
        Elevated = LsapTokenIsElevated(TokenHandle) ||
                   ((SplitLogon || LogonType == Service) &&
                    LsapHoldsElevatingPrivilege(TokenInfo1->Privileges));
        if (Elevated)
        {
            Status = LsapMarkElevatedLogon(TokenHandle);
            if (!NT_SUCCESS(Status))
            {
                ERR("Marking the logon elevated failed (Status 0x%08lx)\n", Status);
                LsapReportUacFailure(0, L"marking the logon elevated", Status, AccountName, LogonType);
                goto done;
            }
        }
    }

    /* An account elevated by something other than Administrators got the Medium label
       from the group list; it runs at High like every elevated account, and the full
       half of a pair below is created from that label */
    if (Elevated &&
        LsapGetIntegrityRid(TokenInfo1) < SECURITY_MANDATORY_HIGH_RID)
    {
        Status = LsapRaiseIntegrityToHigh(TokenHandle, TokenInfo1);
        if (!NT_SUCCESS(Status))
        {
            ERR("Raising an elevated account to High integrity failed (Status 0x%08lx)\n", Status);
            LsapReportUacFailure(1, L"raising integrity", Status, AccountName, LogonType);
            goto done;
        }
    }

    /* An elevated account's interactive logon runs filtered; the elevated token stays linked */
    if (SplitLogon && Elevated)
    {
        Status = LsapCreateLinkedTokens(&TokenHandle,
                                        &ElevatedLogonId,
                                        TokenInfo1,
                                        &RequestMsg->LogonUser.Request.SourceContext,
                                        &OriginLogonId);
        if (!NT_SUCCESS(Status))
        {
            ERR("LsapCreateLinkedTokens failed (Status 0x%08lx)\n", Status);
            LsapReportUacFailure(2, L"linking the tokens", Status, AccountName, LogonType);
            goto done;
        }
    }

    if (TokenInformationType == LsaTokenInformationV1 &&
        LsapIsVirtualizationEligible(LogonType, TokenInfo1, SplitLogon, Elevated))
    {
        ULONG Allowed = TRUE;

        Status = NtSetInformationToken(TokenHandle, TokenVirtualizationAllowed, &Allowed, sizeof(Allowed));
        if (!NT_SUCCESS(Status))
        {
            ERR("Allowing UAC virtualization failed (Status 0x%08lx)\n", Status);
            /* virtualization is a compatibility feature: never fail the logon over it */
            Status = STATUS_SUCCESS;
        }
    }

    if (LogonType == Interactive ||
        LogonType == Batch ||
        LogonType == Service ||
        LogonType == Unlock)
    {
        if (LogonContext->ClientWow64)
        {
            /* LocalAuthInfo holds the 32-bit submit layout; convert the
               descriptors against the client's original buffer address. */
            PLSA_MSV1_0_INTERACTIVE_LOGON32 Info32 = (PLSA_MSV1_0_INTERACTIVE_LOGON32)LocalAuthInfo;
            ULONG Base32 = (ULONG)(ULONG_PTR)RequestMsg->LogonUser.Request.AuthenticationInformation;
            ULONG AuthSize = RequestMsg->LogonUser.Request.AuthenticationInformationLength;

            if (AuthSize < sizeof(*Info32))
            {
                Status = STATUS_INVALID_PARAMETER;
                goto done;
            }

            Status = LsapWow64ConvertString32(&Info32->UserName, Base32, LocalAuthInfo, AuthSize,
                                              &Wow64UserName);
            if (!NT_SUCCESS(Status))
                goto done;

            Status = LsapWow64ConvertString32(&Info32->LogonDomainName, Base32, LocalAuthInfo, AuthSize,
                                              &Wow64DomainName);
            if (!NT_SUCCESS(Status))
                goto done;

            UserName = &Wow64UserName;
            LogonDomainName = &Wow64DomainName;
        }
        else
        {
            UserName = &((PMSV1_0_INTERACTIVE_LOGON)LocalAuthInfo)->UserName;
            LogonDomainName = &((PMSV1_0_INTERACTIVE_LOGON)LocalAuthInfo)->LogonDomainName;
        }
    }
    else
    {
        UserName = AccountName;
        LogonDomainName = AuthenticatingAuthority;
    }

    ClientSession.SessionId = 0;
    NtQueryInformationProcess(LogonContext->ClientProcessHandle,
                              ProcessSessionInformation,
                              &ClientSession,
                              sizeof(ClientSession),
                              NULL);

    Status = LsapSetLogonSessionData(&RequestMsg->LogonUser.Reply.LogonId,
                                     LogonType,
                                     UserName,
                                     LogonDomainName,
                                     TokenInfo1->User.User.Sid,
                                     ClientSession.SessionId);
    if (!NT_SUCCESS(Status))
    {
        ERR("LsapSetLogonSessionData failed (Status 0x%08lx)\n", Status);
        goto done;
    }

    /* The elevated token's session describes the same logon */
    if (ElevatedLogonId.LowPart != 0 || ElevatedLogonId.HighPart != 0)
    {
        Status = LsapSetLogonSessionData(&ElevatedLogonId,
                                         LogonType,
                                         UserName,
                                         LogonDomainName,
                                         TokenInfo1->User.User.Sid,
                                         ClientSession.SessionId);
        if (!NT_SUCCESS(Status))
        {
            ERR("LsapSetLogonSessionData(elevated) failed (Status 0x%08lx)\n", Status);
            goto done;
        }
    }

    /*
     * Duplicate the token handle into the client process.
     * This must be the last step because we cannot
     * close the duplicated token handle in case something fails.
     */
    Status = NtDuplicateObject(NtCurrentProcess(),
                               TokenHandle,
                               LogonContext->ClientProcessHandle,
                               &RequestMsg->LogonUser.Reply.Token,
                               0,
                               0,
                               DUPLICATE_SAME_ACCESS | DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_CLOSE_SOURCE);
    if (!NT_SUCCESS(Status))
    {
        ERR("NtDuplicateObject failed (Status 0x%08lx)\n", Status);
        goto done;
    }

done:
    if (!NT_SUCCESS(Status))
    {
        /* Notify the authentification package of the failure */
        Package->LsaApLogonTerminated(&RequestMsg->LogonUser.Reply.LogonId);

        /* Delete the logon session */
        LsapDeleteLogonSession(&RequestMsg->LogonUser.Reply.LogonId);
        if (ElevatedLogonId.LowPart != 0 || ElevatedLogonId.HighPart != 0)
            LsapDeleteLogonSession(&ElevatedLogonId);

        /* Release the profile buffer */
        LsapFreeClientBuffer((PLSA_CLIENT_REQUEST)LogonContext,
                             RequestMsg->LogonUser.Reply.ProfileBuffer);
        RequestMsg->LogonUser.Reply.ProfileBuffer = NULL;
    }

    if (TokenHandle != NULL)
        NtClose(TokenHandle);

    /* Free the local groups */
    if (LocalGroups != NULL)
    {
        for (i = 0; i < LocalGroups->GroupCount; i++)
        {
            if (LocalGroups->Groups[i].Sid != NULL)
                RtlFreeHeap(RtlGetProcessHeap(), 0, LocalGroups->Groups[i].Sid);
        }

        RtlFreeHeap(RtlGetProcessHeap(), 0, LocalGroups);
    }

    /* Free the local authentication info buffer */
    if (LocalAuthInfo != NULL)
        RtlFreeHeap(RtlGetProcessHeap(), 0, LocalAuthInfo);

    /* Free the token information */
    if (TokenInformation != NULL)
    {
        if (TokenInformationType == LsaTokenInformationNull)
        {
            TokenInfo0 = (PLSA_TOKEN_INFORMATION_NULL)TokenInformation;

            if (TokenInfo0 != NULL)
            {
                if (TokenInfo0->Groups != NULL)
                {
                    for (i = 0; i < TokenInfo0->Groups->GroupCount; i++)
                    {
                        if (TokenInfo0->Groups->Groups[i].Sid != NULL)
                            LsapFreeHeap(TokenInfo0->Groups->Groups[i].Sid);
                    }

                    LsapFreeHeap(TokenInfo0->Groups);
                }

                LsapFreeHeap(TokenInfo0);
            }
        }
        else if (TokenInformationType == LsaTokenInformationV1)
        {
            TokenInfo1 = (PLSA_TOKEN_INFORMATION_V1)TokenInformation;

            if (TokenInfo1 != NULL)
            {
                if (TokenInfo1->User.User.Sid != NULL)
                    LsapFreeHeap(TokenInfo1->User.User.Sid);

                if (TokenInfo1->Groups != NULL)
                {
                    for (i = 0; i < TokenInfo1->Groups->GroupCount; i++)
                    {
                        if (TokenInfo1->Groups->Groups[i].Sid != NULL)
                            LsapFreeHeap(TokenInfo1->Groups->Groups[i].Sid);
                    }

                    LsapFreeHeap(TokenInfo1->Groups);
                }

                if (TokenInfo1->PrimaryGroup.PrimaryGroup != NULL)
                    LsapFreeHeap(TokenInfo1->PrimaryGroup.PrimaryGroup);

                if (TokenInfo1->Privileges != NULL)
                    LsapFreeHeap(TokenInfo1->Privileges);

                if (TokenInfo1->Owner.Owner != NULL)
                    LsapFreeHeap(TokenInfo1->Owner.Owner);

                if (TokenInfo1->DefaultDacl.DefaultDacl != NULL)
                    LsapFreeHeap(TokenInfo1->DefaultDacl.DefaultDacl);

                LsapFreeHeap(TokenInfo1);
            }
        }
        else
        {
            FIXME("TokenInformationType %d is not supported!\n", TokenInformationType);
        }
    }

    /* Free the account name */
    if (AccountName != NULL)
    {
        if (AccountName->Buffer != NULL)
            LsapFreeHeap(AccountName->Buffer);

        LsapFreeHeap(AccountName);
    }

    /* Free the authentication authority */
    if (AuthenticatingAuthority != NULL)
    {
        if (AuthenticatingAuthority->Buffer != NULL)
            LsapFreeHeap(AuthenticatingAuthority->Buffer);

        LsapFreeHeap(AuthenticatingAuthority);
    }

    /* Free the machine name */
    if (MachineName != NULL)
    {
        if (MachineName->Buffer != NULL)
            LsapFreeHeap(MachineName->Buffer);

        LsapFreeHeap(MachineName);
    }

    TRACE("LsapLogonUser done (Status 0x%08lx)\n", Status);

    return Status;
}

/* EOF */
