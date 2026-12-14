/* SPDX-License-Identifier: MIT */
C_ASSERT(sizeof(UKE_BUTTON_MAP) == 432);
C_ASSERT(sizeof(UKE_BINDING) == 12);

static NTSTATUS MapStore(PUKE_PEN_CTX ctx, UKE_BUTTON_MAP *map, BOOLEAN write)
{
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"ButtonMapV1");
    ULONG size = 0, type = 0;
    NTSTATUS status = WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE,
        write ? KEY_SET_VALUE : KEY_QUERY_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) return status;
    if (write) {
        status = WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(*map), map);
    } else {
        status = WdfRegistryQueryValue(key, &name, sizeof(*map), map, &size, &type);
        if (NT_SUCCESS(status) && (size != sizeof(*map) || type != REG_BINARY || !UkeMapValid(map)))
            status = STATUS_INVALID_PARAMETER;
    }
    WdfRegistryClose(key);
    return status;
}

static VOID MapLoad(PUKE_PEN_CTX ctx)
{
    UKE_BUTTON_MAP m = {0};
    if (NT_SUCCESS(MapStore(ctx, &m, FALSE))) ctx->Map = m;
    else {
        ctx->Map.Size = sizeof(m);
        ctx->Map.Version = UKE_MAP_VERSION;
        ctx->Map.DoubleMs = 300;
        ctx->Map.HoldMs = 500;
        ctx->Map.DebounceMs = 30;
    }
}

static VOID MapIo(PUKE_PEN_CTX ctx, WDFREQUEST req, ULONG code, size_t length)
{
    NTSTATUS status;
    size_t bytes = 0;
    UKE_BUTTON_MAP *m = NULL;
    if (code == IOCTL_UKE_PEN_SET_BUTTON_MAP) {
        status = WdfRequestRetrieveInputBuffer(req, sizeof(*m), (PVOID *)&m, NULL);
        if (NT_SUCCESS(status)) {
            if (length != sizeof(*m) || !UkeMapValid(m)) status = STATUS_INVALID_PARAMETER;
            else {
                WdfWaitLockAcquire(ctx->MapWriter, NULL);
                status = MapStore(ctx, m, TRUE);
                if (NT_SUCCESS(status)) {
                    WdfSpinLockAcquire(ctx->Lock);
                    ctx->Map = *m;
                    RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
                    WdfSpinLockRelease(ctx->Lock);
                }
                WdfWaitLockRelease(ctx->MapWriter);
            }
        }
    } else if (code == IOCTL_UKE_PEN_GET_BUTTON_MAP) {
        status = WdfRequestRetrieveOutputBuffer(req, sizeof(*m), (PVOID *)&m, NULL);
        if (NT_SUCCESS(status)) {
            WdfSpinLockAcquire(ctx->Lock);
            *m = ctx->Map;
            WdfSpinLockRelease(ctx->Lock);
            bytes = sizeof(*m);
        }
    } else {
        ULONG *value = NULL;
        status = WdfRequestRetrieveOutputBuffer(req, sizeof(*value), (PVOID *)&value, NULL);
        if (NT_SUCCESS(status)) {
            UKE_BUTTON_RUNTIME *r = &ctx->Buttons;
            WdfSpinLockAcquire(ctx->Lock);
            *value = 0;
            if (r->Count) {
                *value = r->Events[r->Head];
                r->Head = (r->Head + 1U) % 16U;
                r->Count--;
            }
            WdfSpinLockRelease(ctx->Lock);
            bytes = sizeof(*value);
        }
    }
    WdfRequestCompleteWithInformation(req, status, bytes);
}

static VOID MapInputLocked(PUKE_PEN_CTX ctx, int input)
{
    if (ctx->Stopping || ctx->State.BleModel != UKE_PEN_MODEL_M80P) {
        RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
        return;
    }
    if (UkeMapStep(&ctx->State, &ctx->Map, &ctx->Buttons, input, (uke_u64)UkePenNow()))
        WdfTimerStart(ctx->MapTimer, WDF_REL_TIMEOUT_IN_MS(10));
}

static VOID MapTick(WDFTIMER timer)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(WdfTimerGetParentObject(timer));
    WdfSpinLockAcquire(ctx->Lock);
    MapInputLocked(ctx, -1);
    if (!ctx->Stopping && ctx->State.AuxCount) UkePenEmitAuxLocked(ctx);
    WdfSpinLockRelease(ctx->Lock);
}
