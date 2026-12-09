#ifndef TTCU_METER_H
#define TTCU_METER_H

#include <stdbool.h>
#include <stdint.h>

enum { METER_PERIOD_COUNT = 48 };

/* Energy fields ending in _dwh are stored in tenths of a Wh.
 * Set export_valid only if both readings satisfy the adapter's time-skew limit. */
typedef struct {
    uint64_t source_id;
    uint64_t sequence;
    uint64_t observed_ms;
    uint64_t import_dwh;
    uint64_t export_dwh;
    bool import_valid;
    bool export_valid;
    uint8_t period;
} MeterSample;

typedef enum {
    METER_IDLE,
    METER_CHARGING,
    METER_V2G,
    METER_COMPENSATING,
    METER_COMP_DONE,
    METER_FROZEN,
    METER_CLOSED
} MeterPhase;

typedef enum {
    METER_FAULT_NONE,
    METER_FAULT_COMMUNICATION,
    METER_FAULT_METER_STATUS,
    METER_FAULT_SOURCE_CHANGED,
    METER_FAULT_COUNTER_ROLLBACK,
    METER_FAULT_COUNTER_RANGE,
    METER_FAULT_STALE_SAMPLE
} MeterFault;

typedef enum {
    METER_EVENT_OPEN,
    METER_EVENT_SAMPLE,
    METER_EVENT_V2G_BEGIN,
    METER_EVENT_V2G_END,
    METER_EVENT_FAULT,
    METER_EVENT_STOP
} MeterEventType;

typedef struct {
    MeterEventType type;
    uint64_t session_id;
    uint64_t now_ms;
    /* Required for OPEN and SAMPLE. Other events use the latest accepted sample. */
    const MeterSample *sample;
    MeterFault fault;
} MeterEvent;

typedef enum {
    METER_IGNORED,
    METER_APPLIED,
    METER_NEEDS_SAMPLE,
    METER_SETTLED
} MeterStepResult;

typedef struct {
    uint64_t session_id;
    MeterPhase phase;
    MeterFault fault;
    uint64_t import_dwh;
    uint64_t export_dwh;
    uint64_t import_at_ms;
    uint64_t export_at_ms;
    uint64_t charged_dwh;
    uint64_t compensation_target_dwh;
} MeterSnapshot;

typedef struct {
    MeterSnapshot end;
    MeterPhase ended_from;
    uint64_t start_import_dwh;
    uint64_t start_export_dwh;
    uint64_t closed_at_ms;
    uint64_t period_dwh[METER_PERIOD_COUNT];
} MeterSettlement;

/* Storage is allocated by the caller. Only the state thread writes it via this API. */
typedef struct {
    MeterSnapshot view;
    MeterSample last_sample;
    uint64_t max_sample_age_ms;
    uint64_t last_event_ms;
    uint64_t start_import_dwh;
    uint64_t start_export_dwh;
    uint64_t v2g_start_import_dwh;
    uint64_t v2g_start_export_dwh;
    uint64_t v2g_start_sequence;
    uint64_t closed_at_ms;
    MeterPhase ended_from;
    uint64_t period_dwh[METER_PERIOD_COUNT];
    bool v2g_seen;
} MeterSession;

void meter_session_init(MeterSession *session, uint64_t max_sample_age_ms);
MeterStepResult meter_session_step(MeterSession *session, const MeterEvent *event);
MeterSnapshot meter_session_snapshot(const MeterSession *session);
bool meter_session_read_settlement(const MeterSession *session, MeterSettlement *out);
/* Call on the state thread after the order worker has accepted durable ownership. */
bool meter_session_release(MeterSession *session, uint64_t session_id);

typedef enum { METER_HIGH_WORD_FIRST, METER_LOW_WORD_FIRST } MeterWordOrder;

/* words contain decoded Modbus register values, with one uint16_t per register. */
bool meter_decode_energy(const uint16_t words[4], MeterWordOrder order,
                         bool signed_register, uint64_t *out_dwh);

typedef struct {
    uint8_t seq26[2];
    uint8_t seq34[4];
    uint8_t seq44[4];
} MeterEth14Fields;

MeterEth14Fields meter_eth14_fields(const MeterSnapshot *snapshot);

#endif
