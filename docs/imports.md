# System imports the game calls

`default.xex` (USA) imports **355** functions from the Xbox 360 kernel (`xboxkrnl.exe`) and the system library (`xam.xex`). The recompiled code calls each one as `__imp__<name>`, and each needs a Windows implementation in the runtime. For now every one is a stub that logs its name the first time it's called (see `runtime/`).

Regenerate after a recompile with `python -I scripts/list_imports.py ppc/ppc_recomp_shared.h > docs/imports.md`.

| Area | Count |
|---|---|
| Threads, sync and timing | 61 |
| Memory | 25 |
| Files and I/O | 14 |
| Graphics (Xenos GPU) | 22 |
| Audio | 22 |
| Input | 4 |
| Profiles, saves and content | 45 |
| Xbox Live and networking | 97 |
| System settings, messages and notifications | 26 |
| Runtime library and strings | 13 |
| Kernel misc and debugging | 25 |
| Uncategorized | 1 |

## Threads, sync and timing (61)

`ExCreateThread`, `ExTerminateThread`, `KeAcquireSpinLockAtRaisedIrql`, `KeBugCheck`, `KeBugCheckEx`, `KeDelayExecutionThread`, `KeEnableFpuExceptions`, `KeEnterCriticalRegion`, `KeGetCurrentProcessType`, `KeInitializeSemaphore`, `KeLeaveCriticalRegion`, `KeLockL2`, `KePulseEvent`, `KeQueryBasePriorityThread`, `KeQueryPerformanceFrequency`, `KeQuerySystemTime`, `KeRaiseIrqlToDpcLevel`, `KeReleaseSemaphore`, `KeReleaseSpinLockFromRaisedIrql`, `KeResetEvent`, `KeResumeThread`, `KeSetAffinityThread`, `KeSetBasePriorityThread`, `KeSetDisableBoostThread`, `KeSetEvent`, `KeTlsAlloc`, `KeTlsFree`, `KeTlsGetValue`, `KeTlsSetValue`, `KeTryToAcquireSpinLockAtRaisedIrql`, `KeUnlockL2`, `KeWaitForMultipleObjects`, `KeWaitForSingleObject`, `KfAcquireSpinLock`, `KfLowerIrql`, `KfReleaseSpinLock`, `KiApcNormalRoutineNop`, `NtCancelTimer`, `NtClearEvent`, `NtClose`, `NtCreateEvent`, `NtCreateSemaphore`, `NtCreateTimer`, `NtDuplicateObject`, `NtPulseEvent`, `NtReleaseSemaphore`, `NtResumeThread`, `NtSetEvent`, `NtSetTimerEx`, `NtSignalAndWaitForSingleObjectEx`, `NtSuspendThread`, `NtWaitForMultipleObjectsEx`, `NtWaitForSingleObjectEx`, `NtYieldExecution`, `ObDereferenceObject`, `ObLookupThreadByThreadId`, `ObReferenceObjectByHandle`, `RtlEnterCriticalSection`, `RtlInitializeCriticalSection`, `RtlLeaveCriticalSection`, `RtlTryEnterCriticalSection`

## Memory (25)

`ExAllocatePool`, `ExAllocatePoolWithTag`, `ExFreePool`, `MmAllocatePhysicalMemory`, `MmAllocatePhysicalMemoryEx`, `MmFreePhysicalMemory`, `MmGetPhysicalAddress`, `MmQueryAddressProtect`, `MmQueryAllocationSize`, `MmQueryStatistics`, `MmSetAddressProtect`, `NtAllocateVirtualMemory`, `NtFreeVirtualMemory`, `NtProtectVirtualMemory`, `NtQueryVirtualMemory`, `RtlCompareMemory`, `RtlCompareMemoryUlong`, `RtlFillMemoryUlong`, `XexCheckExecutablePrivilege`, `XexGetModuleHandle`, `XexGetModuleSection`, `XexGetProcedureAddress`, `XexLoadImage`, `XexUnloadImage`, `XexUnloadImageAndExitThread`

## Files and I/O (14)

`FscGetCacheElementCount`, `FscSetCacheElementCount`, `NtCreateFile`, `NtFlushBuffersFile`, `NtOpenFile`, `NtQueryDirectoryFile`, `NtQueryFullAttributesFile`, `NtQueryInformationFile`, `NtQueryVolumeInformationFile`, `NtReadFile`, `NtSetInformationFile`, `NtWriteFile`, `ObCreateSymbolicLink`, `ObDeleteSymbolicLink`

## Graphics (Xenos GPU) (22)

`VdCallGraphicsNotificationRoutines`, `VdEnableDisableClockGating`, `VdEnableRingBufferRPtrWriteBack`, `VdGetCurrentDisplayGamma`, `VdGetCurrentDisplayInformation`, `VdGetSystemCommandBuffer`, `VdInitializeEngines`, `VdInitializeRingBuffer`, `VdInitializeScalerCommandBuffer`, `VdIsHSIOTrainingSucceeded`, `VdPersistDisplay`, `VdQuerySystemCommandBuffer`, `VdQueryVideoFlags`, `VdQueryVideoMode`, `VdRetrainEDRAM`, `VdRetrainEDRAMWorker`, `VdSetDisplayMode`, `VdSetGraphicsInterruptCallback`, `VdSetSystemCommandBuffer`, `VdSetSystemCommandBufferGpuIdentifierAddress`, `VdShutdownEngines`, `VdSwap`

## Audio (22)

`XAudioGetVoiceCategoryVolume`, `XAudioGetVoiceCategoryVolumeChangeMask`, `XAudioQueryDriverPerformance`, `XAudioRegisterRenderDriverClient`, `XAudioSubmitRenderDriverFrame`, `XAudioUnregisterRenderDriverClient`, `XMACreateContext`, `XMADisableContext`, `XMAEnableContext`, `XMAGetOutputBufferReadOffset`, `XMAGetOutputBufferWriteOffset`, `XMAInitializeContext`, `XMAIsInputBuffer0Valid`, `XMAIsInputBuffer1Valid`, `XMAIsOutputBufferValid`, `XMAReleaseContext`, `XMASetInputBuffer0`, `XMASetInputBuffer0Valid`, `XMASetInputBuffer1`, `XMASetInputBuffer1Valid`, `XMASetOutputBufferReadOffset`, `XMASetOutputBufferValid`

## Input (4)

`XamInputGetCapabilities`, `XamInputGetKeystrokeEx`, `XamInputGetState`, `XamInputSetState`

## Profiles, saves and content (45)

`XamContentClose`, `XamContentCreateDeviceEnumerator`, `XamContentCreateEnumerator`, `XamContentCreateEx`, `XamContentDelete`, `XamContentFlush`, `XamContentGetCreator`, `XamContentGetDeviceData`, `XamContentGetDeviceName`, `XamContentGetDeviceState`, `XamContentGetLicenseMask`, `XamContentGetThumbnail`, `XamContentInstall`, `XamContentLaunchImage`, `XamContentResolve`, `XamContentSetThumbnail`, `XamReadTileToTexture`, `XamShowAchievementsUI`, `XamShowDeviceSelectorUI`, `XamShowDirtyDiscErrorUI`, `XamShowFriendRequestUI`, `XamShowFriendsUI`, `XamShowGameInviteUI`, `XamShowGamerCardUIForXUID`, `XamShowKeyboardUI`, `XamShowMarketplaceUI`, `XamShowMessageBoxUI`, `XamShowMessageBoxUIEx`, `XamShowMessageComposeUI`, `XamShowMessagesUI`, `XamShowPlayerReviewUI`, `XamShowPlayersUI`, `XamShowQuickChatUI`, `XamShowSigninUI`, `XamShowSigninUIp`, `XamShowVoiceMailUI`, `XamUserAreUsersFriends`, `XamUserCheckPrivilege`, `XamUserCreateAchievementEnumerator`, `XamUserCreateStatsEnumerator`, `XamUserGetName`, `XamUserGetSigninState`, `XamUserGetXUID`, `XamUserReadProfileSettings`, `XamUserWriteProfileSettings`

## Xbox Live and networking (97)

`NetDll_WSACancelOverlappedIO`, `NetDll_WSACleanup`, `NetDll_WSACloseEvent`, `NetDll_WSACreateEvent`, `NetDll_WSAEventSelect`, `NetDll_WSAGetLastError`, `NetDll_WSAGetOverlappedResult`, `NetDll_WSARecv`, `NetDll_WSARecvFrom`, `NetDll_WSAResetEvent`, `NetDll_WSASend`, `NetDll_WSASendTo`, `NetDll_WSASetEvent`, `NetDll_WSASetLastError`, `NetDll_WSAStartup`, `NetDll_WSAWaitForMultipleEvents`, `NetDll_XNetCleanup`, `NetDll_XNetConnect`, `NetDll_XNetCreateKey`, `NetDll_XNetDnsLookup`, `NetDll_XNetDnsRelease`, `NetDll_XNetGetBroadcastVersionStatus`, `NetDll_XNetGetConnectStatus`, `NetDll_XNetGetDebugXnAddr`, `NetDll_XNetGetEthernetLinkStatus`, `NetDll_XNetGetOpt`, `NetDll_XNetGetTitleXnAddr`, `NetDll_XNetInAddrToServer`, `NetDll_XNetInAddrToString`, `NetDll_XNetInAddrToXnAddr`, `NetDll_XNetQosGetListenStats`, `NetDll_XNetQosListen`, `NetDll_XNetQosLookup`, `NetDll_XNetQosRelease`, `NetDll_XNetQosServiceLookup`, `NetDll_XNetRandom`, `NetDll_XNetRegisterKey`, `NetDll_XNetServerToInAddr`, `NetDll_XNetSetOpt`, `NetDll_XNetStartup`, `NetDll_XNetTsAddrToInAddr`, `NetDll_XNetUnregisterInAddr`, `NetDll_XNetUnregisterKey`, `NetDll_XNetXnAddrToInAddr`, `NetDll_XNetXnAddrToMachineId`, `NetDll_XnpCapture`, `NetDll_XnpConfig`, `NetDll_XnpConfigUPnP`, `NetDll_XnpEthernetInterceptRecv`, `NetDll_XnpEthernetInterceptSetCallbacks`, `NetDll_XnpEthernetInterceptXmit`, `NetDll_XnpGetActiveSocketList`, `NetDll_XnpGetConfigStatus`, `NetDll_XnpGetVlanXboxName`, `NetDll_XnpLoadConfigParams`, `NetDll_XnpLoadMachineAccount`, `NetDll_XnpLogonClearQEvent`, `NetDll_XnpLogonGetQFlags`, `NetDll_XnpLogonGetQVals`, `NetDll_XnpLogonGetStatus`, `NetDll_XnpLogonSetPState`, `NetDll_XnpLogonSetQEvent`, `NetDll_XnpLogonSetQFlags`, `NetDll_XnpLogonSetQVals`, `NetDll_XnpNoteSystemTime`, `NetDll_XnpRegisterKeyForCallerType`, `NetDll_XnpSaveConfigParams`, `NetDll_XnpSaveMachineAccount`, `NetDll_XnpSetVlanXboxName`, `NetDll_XnpUnregisterKeyForCallerType`, `NetDll___WSAFDIsSet`, `NetDll_accept`, `NetDll_bind`, `NetDll_closesocket`, `NetDll_connect`, `NetDll_getpeername`, `NetDll_getsockname`, `NetDll_getsockopt`, `NetDll_inet_addr`, `NetDll_ioctlsocket`, `NetDll_listen`, `NetDll_recv`, `NetDll_recvfrom`, `NetDll_select`, `NetDll_send`, `NetDll_sendto`, `NetDll_setsockopt`, `NetDll_shutdown`, `NetDll_socket`, `XNetLogonGetMachineID`, `XNetLogonGetTitleID`, `XamSessionCreateHandle`, `XamSessionRefObjByHandle`, `XamVoiceClose`, `XamVoiceCreate`, `XamVoiceHeadsetPresent`, `XamVoiceSubmitPacket`

## System settings, messages and notifications (26)

`XCustomSetAction`, `XGetAVPack`, `XGetGameRegion`, `XGetLanguage`, `XGetVideoMode`, `XMsgCancelIORequest`, `XMsgInProcessCall`, `XMsgStartIORequest`, `XMsgStartIORequestEx`, `XMsgSystemProcessCall`, `XNotifyGetNext`, `XamAlloc`, `XamCreateEnumeratorHandle`, `XamEnumerate`, `XamFree`, `XamGetExecutionId`, `XamGetPrivateEnumStructureFromHandle`, `XamGetSystemVersion`, `XamLoaderGetLaunchData`, `XamLoaderGetLaunchDataSize`, `XamLoaderLaunchTitle`, `XamLoaderSetLaunchData`, `XamLoaderTerminateTitle`, `XamNotifyCreateListener`, `XamParseGamerTileKey`, `XamWriteGamerTile`

## Runtime library and strings (13)

`RtlImageXexHeaderField`, `RtlInitAnsiString`, `RtlMultiByteToUnicodeN`, `RtlNtStatusToDosError`, `RtlRaiseException`, `RtlTimeFieldsToTime`, `RtlTimeToTimeFields`, `RtlUnicodeToMultiByteN`, `RtlUnwind`, `__C_specific_handler`, `_vsnprintf`, `sprintf`, `vsprintf`

## Kernel misc and debugging (25)

`DbgPrint`, `ExGetXConfigSetting`, `ExRegisterTitleTerminateNotification`, `HalReturnToFirmware`, `NtCreateIoCompletion`, `NtQueueApcThread`, `NtRemoveIoCompletion`, `NtSetIoCompletion`, `ObOpenObjectByName`, `ObOpenObjectByPointer`, `XeCryptAesEcb`, `XeCryptAesKey`, `XeCryptBnQwNeRsaKeyGen`, `XeCryptBnQwNeRsaPrvCrypt`, `XeCryptBnQwNeRsaPubCrypt`, `XeCryptBnQw_SwapDwQwLeBe`, `XeCryptRandom`, `XeCryptRc4Ecb`, `XeCryptRc4Key`, `XeCryptShaFinal`, `XeCryptShaInit`, `XeCryptShaUpdate`, `XeKeysGetKey`, `XeKeysGetKeyProperties`, `XeKeysQwNeRsaPrvCrypt`

## Uncategorized (1)

`Refresh`

