#include "ttcu_meter.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

static void require(bool condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "FAILED: %s\n", message);
        exit(EXIT_FAILURE);
    }
}

static MeterSample sample(uint64_t source, uint64_t sequence, uint64_t observed_ms,
                          uint64_t import_dwh, uint64_t export_dwh, uint8_t period)
{
    return (MeterSample){
        .source_id = source, .sequence = sequence, .observed_ms = observed_ms,
        .import_dwh = import_dwh, .export_dwh = export_dwh,
        .import_valid = true, .export_valid = true, .period = period
    };
}

static MeterStepResult reading(MeterSession *gun, MeterEventType type, uint64_t id,
                               const MeterSample *value)
{
    return meter_session_step(gun, &(MeterEvent){
        .type = type, .session_id = id, .now_ms = value->observed_ms, .sample = value
    });
}

static MeterStepResult command(MeterSession *gun, MeterEventType type, uint64_t id,
                               uint64_t now_ms)
{
    return meter_session_step(gun, &(MeterEvent){
        .type = type, .session_id = id, .now_ms = now_ms
    });
}

static MeterSettlement settle(MeterSession *gun, uint64_t id, uint64_t now_ms)
{
    MeterSettlement settlement;
    require(command(gun, METER_EVENT_STOP, id, now_ms) == METER_SETTLED, "close order");
    require(meter_session_read_settlement(gun, &settlement), "read closed order");

    uint64_t total = 0;
    for (int period = 0; period < METER_PERIOD_COUNT; ++period) {
        total += settlement.period_dwh[period];
    }
    require(total == settlement.end.charged_dwh, "periods reconcile to order");
    return settlement;
}

int main(void)
{
    const uint64_t order_a = 101;
    const uint64_t order_b = 102;
    MeterSession gun_a, gun_b;
    meter_session_init(&gun_a, 1000);
    meter_session_init(&gun_b, 1000);

    MeterSample a = sample(2, 1, 1000, 100000, 5000, 10);
    MeterSample b = sample(3, 1, 1000, 40000, 0, 10);
    require(reading(&gun_a, METER_EVENT_OPEN, order_a, &a) == METER_APPLIED, "open A");
    require(reading(&gun_b, METER_EVENT_OPEN, order_b, &b) == METER_APPLIED, "open B");

    a = sample(2, 2, 1500, 102000, 5000, 10);
    b = sample(3, 2, 1500, 40350, 0, 10);
    require(reading(&gun_a, METER_EVENT_SAMPLE, order_a, &a) == METER_APPLIED, "A charges");
    require(reading(&gun_a, METER_EVENT_SAMPLE, order_a, &a) == METER_IGNORED,
            "duplicate A sample");
    require(reading(&gun_b, METER_EVENT_SAMPLE, order_b, &b) == METER_APPLIED, "B charges");
    require(command(&gun_a, METER_EVENT_V2G_BEGIN, order_a, 1500) == METER_APPLIED,
            "start V2G");
    require(command(&gun_a, METER_EVENT_V2G_END, order_a, 1600) == METER_NEEDS_SAMPLE,
            "V2G end needs a new pair");

    require(meter_session_step(&gun_b, &(MeterEvent){
        .type = METER_EVENT_FAULT, .session_id = order_b, .now_ms = 1750,
        .fault = METER_FAULT_COMMUNICATION
    }) == METER_APPLIED, "freeze B");
    b = sample(3, 3, 1900, 40900, 0, 10);
    require(reading(&gun_b, METER_EVENT_SAMPLE, order_b, &b) == METER_IGNORED,
            "recovered B stays frozen");

    a = sample(2, 3, 2000, 102000, 6000, 11);
    require(reading(&gun_a, METER_EVENT_SAMPLE, order_a, &a) == METER_APPLIED,
            "measure net export");
    require(command(&gun_a, METER_EVENT_V2G_END, order_a, 2000) == METER_APPLIED,
            "enter compensation");
    require(meter_session_snapshot(&gun_a).compensation_target_dwh == 103000,
            "A compensation target");
    a = sample(2, 4, 2500, 103200, 6000, 11);
    require(reading(&gun_a, METER_EVENT_SAMPLE, order_a, &a) == METER_APPLIED,
            "A crosses target");

    MeterSettlement settled_a = settle(&gun_a, order_a, 2600);
    MeterSettlement settled_b = settle(&gun_b, order_b, 2600);
    require(settled_a.period_dwh[10] == 2000 && settled_a.period_dwh[11] == 200,
            "A keeps 200 Wh and bills 20 Wh after compensation");
    require(settled_b.end.fault == METER_FAULT_COMMUNICATION &&
            settled_b.end.charged_dwh == 350 && settled_b.end.import_dwh == 40350,
            "B bills only the last trusted 35 Wh");

    require(command(&gun_a, METER_EVENT_STOP, order_a, 2700) == METER_IGNORED,
            "repeated STOP does not settle again");
    MeterSettlement retry;
    require(meter_session_read_settlement(&gun_a, &retry) &&
            retry.end.charged_dwh == settled_a.end.charged_dwh &&
            retry.closed_at_ms == settled_a.closed_at_ms, "same settlement on retry");
    require(!meter_session_release(&gun_a, order_b), "reject release with another ID");
    /* In production the order worker commits the immutable record before this call. */
    require(meter_session_release(&gun_a, order_a), "release committed order");
    a = sample(2, 5, 3000, 104000, 6000, 11);
    require(reading(&gun_a, METER_EVENT_OPEN, 103, &a) == METER_APPLIED &&
            meter_session_snapshot(&gun_a).charged_dwh == 0, "start next A order cleanly");

    const uint16_t words[4] = { 0, 0, 1, 0x2345 };
    uint64_t decoded_dwh = 0;
    require(meter_decode_energy(words, METER_HIGH_WORD_FIRST, true, &decoded_dwh) &&
            decoded_dwh == UINT64_C(0x12345), "decode high-word-first register");
    MeterEth14Fields fields = meter_eth14_fields(&settled_a.end);
    require(fields.seq26[0] == 22 && fields.seq26[1] == 0 &&
            fields.seq34[0] == 0x50 && fields.seq34[1] == 0x28,
            "encode 0x14 quantities from closed readings");

    printf("A: %" PRIu64 " Wh after V2G compensation\n", settled_a.end.charged_dwh / 10);
    printf("B: %" PRIu64 " Wh frozen on meter fault\n", settled_b.end.charged_dwh / 10);
    puts("Period totals, settlement retry, next order, and wire fields verified.");
    return EXIT_SUCCESS;
}
