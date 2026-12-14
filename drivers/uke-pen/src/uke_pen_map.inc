/* SPDX-License-Identifier: MIT */
/* Called under the pen state lock. Time uses interrupt-time units (100 ns). */
#define MAP_MS(x) ((uke_u64)(x) * 10000U)
int UkeMapValid(const UKE_BUTTON_MAP *m)
{
    uke_u32 i, j;
    if (!m || m->Size != sizeof(*m) || m->Version != UKE_MAP_VERSION ||
        m->Count > UKE_MAP_CAP || m->Flags || m->DoubleMs < 100U ||
        m->DoubleMs > 1000U || m->HoldMs < 200U || m->HoldMs > 3000U ||
        m->DebounceMs > 100U) return 0;
    for (i = 0; i < 5U; ++i) if (m->Reserved[i]) return 0;
    for (i = 0; i < m->Count; ++i) {
        const UKE_BINDING *b = &m->Entries[i];
        if (!b->Source || b->Trigger > UkeHold || b->Type > UkeNotify ||
            b->Flags || b->Reserved || (b->Type != UkeKeyboard && b->Modifiers)) return 0;
        if ((b->Type == UkeKeyboard && (b->Usage < 4U || b->Usage > 0xDFU)) ||
            (b->Type == UkeConsumer && (!b->Usage || b->Usage > 0x3FFU)) ||
            (b->Type == UkeNotify && !b->Usage) || (b->Type == UkeNone && b->Usage)) return 0;
        for (j = 0; j < i; ++j)
            if (m->Entries[j].Source == b->Source && m->Entries[j].Trigger == b->Trigger) return 0;
    }
    return 1;
}

static const UKE_BINDING *FindBinding(const UKE_BUTTON_MAP *m, uke_u8 source, uke_u8 trigger)
{
    uke_u32 i;
    for (i = 0; i < m->Count; ++i)
        if (m->Entries[i].Source == source && m->Entries[i].Trigger == trigger)
            return &m->Entries[i];
    return 0;
}

static void SendBinding(UKE_PEN_STATE *s, UKE_BUTTON_RUNTIME *r, const UKE_BINDING *b)
{
    if (!b || !b->Type) return;
    if (b->Type == UkeNotify) {
        if (r->Count == 16U) { s->ReportsDropped++; return; }
        r->Events[(r->Head + r->Count++) % 16U] = b->Usage;
        return;
    }
    if (s->AuxCount > UKE_PEN_AUX_QUEUE_CAP - 2U) { s->ReportsDropped++; return; }
    if (b->Type == UkeKeyboard) {
        UkePenAuxPushKeyTap(s, b->Modifiers, (uke_u8)b->Usage);
    } else {
        uke_u8 data[3] = {UKE_CONSUMER_ID, (uke_u8)b->Usage, (uke_u8)(b->Usage >> 8)};
        UkePenAuxPush(s, data, 3U);
        data[1] = data[2] = 0U;
        UkePenAuxPush(s, data, 3U);
    }
}

/* input -1 advances timers, 0 releases the single BLE body usage. */
int UkeMapStep(UKE_PEN_STATE *s, const UKE_BUTTON_MAP *m,
               UKE_BUTTON_RUNTIME *r, int input, uke_u64 now)
{
    const UKE_BINDING *hold;
    if (r->Pending && ((now >= r->PendingUntil && r->Held != r->Pending) || (input > 0 && input != r->Pending))) {
        SendBinding(s, r, FindBinding(m, r->Pending, UkeClick));
        r->Pending = 0;
    }
    if (r->Held) {
        hold = FindBinding(m, r->Held, UkeHold);
        if (now - r->Start >= MAP_MS(5000)) {
            r->Held = 0; /* lost release */
        } else if (hold && !r->LongSent && now - r->Start >= MAP_MS(m->HoldMs)) {
            if (r->Pending) {
                SendBinding(s, r, FindBinding(m, r->Pending, UkeClick));
                r->Pending = 0;
            }
            SendBinding(s, r, hold);
            r->LongSent = 1;
        }
    }
    if (input >= 0 && input != r->Held) {
        if (r->Held) {
            SendBinding(s, r, FindBinding(m, r->Held, UkeUp));
            if (!r->LongSent) {
                if (r->Pending == r->Held) {
                    SendBinding(s, r, FindBinding(m, r->Held, UkeDouble));
                    r->Pending = 0;
                } else if (input == 0 && FindBinding(m, r->Held, UkeDouble)) {
                    r->Pending = r->Held;
                    r->PendingUntil = now + MAP_MS(m->DoubleMs);
                } else {
                    SendBinding(s, r, FindBinding(m, r->Held, UkeClick));
                }
            }
            r->Held = 0;
        }
        if (input > 0 && (input != r->LastSource || now - r->LastDown >= MAP_MS(m->DebounceMs))) {
            r->Held = r->LastSource = (uke_u8)input;
            r->Start = r->LastDown = now;
            r->LongSent = 0;
            SendBinding(s, r, FindBinding(m, r->Held, UkeDown));
        }
    }
    return r->Held || r->Pending;
}
