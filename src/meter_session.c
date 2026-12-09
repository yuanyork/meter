#include "ttcu_meter.h"

#include <string.h>

void meter_session_init(MeterSession *session, uint64_t max_sample_age_ms)
{
    *session = (MeterSession){ .max_sample_age_ms = max_sample_age_ms };
}

static bool is_fresh(const MeterSession *session, uint64_t observed_ms, uint64_t now_ms)
{
    return observed_ms <= now_ms && now_ms - observed_ms <= session->max_sample_age_ms;
}

static bool usable_sample(const MeterSession *session, const MeterSample *sample,
                          uint64_t now_ms)
{
    return sample && sample->import_valid && sample->source_id != 0 &&
           sample->sequence != 0 && sample->period < METER_PERIOD_COUNT &&
           is_fresh(session, sample->observed_ms, now_ms);
}

static void store_readings(MeterSession *session, const MeterSample *sample)
{
    session->last_sample = *sample;
    session->view.import_dwh = sample->import_dwh;
    session->view.import_at_ms = sample->observed_ms;
    if (sample->export_valid) {
        session->view.export_dwh = sample->export_dwh;
        session->view.export_at_ms = sample->observed_ms;
    }
}

static MeterStepResult open_session(MeterSession *session, const MeterEvent *event)
{
    const MeterSample *sample = event->sample;
    if (session->view.phase != METER_IDLE || event->session_id == 0) {
        return METER_IGNORED;
    }
    if (!usable_sample(session, sample, event->now_ms) || !sample->export_valid) {
        return METER_NEEDS_SAMPLE;
    }
    session->view.session_id = event->session_id;
    session->view.phase = METER_CHARGING;
    session->last_event_ms = event->now_ms;
    session->start_import_dwh = sample->import_dwh;
    session->start_export_dwh = sample->export_dwh;
    store_readings(session, sample);
    return METER_APPLIED;
}

static MeterStepResult freeze_session(MeterSession *session, MeterFault fault)
{
    if (session->view.phase == METER_FROZEN || fault == METER_FAULT_NONE) {
        return METER_IGNORED;
    }
    session->view.fault = fault;
    session->view.phase = METER_FROZEN;
    return METER_APPLIED;
}

static void add_billable_energy(MeterSession *session, uint8_t period, uint64_t delta_dwh)
{
    session->period_dwh[period] += delta_dwh;
    session->view.charged_dwh += delta_dwh;
}

static MeterStepResult on_sample(MeterSession *session, const MeterEvent *event)
{
    const MeterSample *sample = event->sample;
    if (session->view.phase == METER_FROZEN ||
        !usable_sample(session, sample, event->now_ms) ||
        sample->observed_ms < session->last_sample.observed_ms) {
        return METER_IGNORED;
    }
    if (sample->source_id != session->last_sample.source_id) {
        return freeze_session(session, METER_FAULT_SOURCE_CHANGED);
    }
    if (sample->sequence <= session->last_sample.sequence) {
        return METER_IGNORED;
    }
    if (sample->import_dwh < session->view.import_dwh ||
        (sample->export_valid && sample->export_dwh < session->view.export_dwh)) {
        return freeze_session(session, METER_FAULT_COUNTER_ROLLBACK);
    }

    uint64_t delta_dwh = sample->import_dwh - session->view.import_dwh;
    store_readings(session, sample);

    switch (session->view.phase) {
    case METER_CHARGING:
    case METER_COMP_DONE:
        add_billable_energy(session, sample->period, delta_dwh);
        break;
    case METER_COMPENSATING:
        if (sample->import_dwh >= session->view.compensation_target_dwh) {
            add_billable_energy(session, sample->period,
                                sample->import_dwh - session->view.compensation_target_dwh);
            session->view.phase = METER_COMP_DONE;
        }
        break;
    default:
        break;
    }
    return METER_APPLIED;
}

static MeterStepResult begin_v2g(MeterSession *session, uint64_t now_ms)
{
    if (session->view.phase != METER_CHARGING || session->v2g_seen) {
        return METER_IGNORED;
    }
    if (!session->last_sample.export_valid ||
        !is_fresh(session, session->last_sample.observed_ms, now_ms)) {
        return METER_NEEDS_SAMPLE;
    }
    session->v2g_start_import_dwh = session->view.import_dwh;
    session->v2g_start_export_dwh = session->view.export_dwh;
    session->v2g_start_sequence = session->last_sample.sequence;
    session->v2g_seen = true;
    session->view.phase = METER_V2G;
    return METER_APPLIED;
}

static MeterStepResult end_v2g(MeterSession *session, uint64_t now_ms)
{
    if (session->view.phase != METER_V2G) {
        return METER_IGNORED;
    }
    if (!session->last_sample.export_valid ||
        session->last_sample.sequence == session->v2g_start_sequence ||
        !is_fresh(session, session->last_sample.observed_ms, now_ms)) {
        return METER_NEEDS_SAMPLE;
    }

    uint64_t imported = session->view.import_dwh - session->v2g_start_import_dwh;
    uint64_t exported = session->view.export_dwh - session->v2g_start_export_dwh;
    if (exported <= imported) {
        session->view.phase = METER_CHARGING;
        return METER_APPLIED;
    }

    uint64_t deficit = exported - imported;
    if (deficit > UINT64_MAX - session->view.import_dwh) {
        return freeze_session(session, METER_FAULT_COUNTER_RANGE);
    }
    session->view.compensation_target_dwh = session->view.import_dwh + deficit;
    session->view.phase = METER_COMPENSATING;
    return METER_APPLIED;
}

MeterStepResult meter_session_step(MeterSession *session, const MeterEvent *event)
{
    if (event->type == METER_EVENT_OPEN) {
        return open_session(session, event);
    }
    if (session->view.phase == METER_IDLE || session->view.phase == METER_CLOSED ||
        event->session_id != session->view.session_id || event->now_ms < session->last_event_ms) {
        return METER_IGNORED;
    }
    session->last_event_ms = event->now_ms;

    switch (event->type) {
    case METER_EVENT_SAMPLE:
        return on_sample(session, event);
    case METER_EVENT_V2G_BEGIN:
        return begin_v2g(session, event->now_ms);
    case METER_EVENT_V2G_END:
        return end_v2g(session, event->now_ms);
    case METER_EVENT_FAULT:
        return freeze_session(session, event->fault);
    case METER_EVENT_STOP:
        session->ended_from = session->view.phase;
        if (!is_fresh(session, session->view.import_at_ms, event->now_ms) ||
            !is_fresh(session, session->view.export_at_ms, event->now_ms)) {
            freeze_session(session, METER_FAULT_STALE_SAMPLE);
        }
        session->closed_at_ms = event->now_ms;
        session->view.phase = METER_CLOSED;
        return METER_SETTLED;
    case METER_EVENT_OPEN:
        break;
    }
    return METER_IGNORED;
}

MeterSnapshot meter_session_snapshot(const MeterSession *session)
{
    return session->view;
}

bool meter_session_read_settlement(const MeterSession *session, MeterSettlement *out)
{
    if (session->view.phase != METER_CLOSED) {
        return false;
    }
    *out = (MeterSettlement){
        .end = session->view,
        .ended_from = session->ended_from,
        .start_import_dwh = session->start_import_dwh,
        .start_export_dwh = session->start_export_dwh,
        .closed_at_ms = session->closed_at_ms
    };
    memcpy(out->period_dwh, session->period_dwh, sizeof out->period_dwh);
    return true;
}

bool meter_session_release(MeterSession *session, uint64_t session_id)
{
    if (session->view.phase != METER_CLOSED || session->view.session_id != session_id) {
        return false;
    }
    meter_session_init(session, session->max_sample_age_ms);
    return true;
}
