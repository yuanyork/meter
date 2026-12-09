#include "ttcu_meter.h"

bool meter_decode_energy(const uint16_t words[4], MeterWordOrder order,
                         bool signed_register, uint64_t *out_dwh)
{
    uint64_t value = 0;
    for (int i = 0; i < 4; ++i) {
        int index = order == METER_HIGH_WORD_FIRST ? i : 3 - i;
        value = (value << 16) | words[index];
    }
    if (signed_register && value > INT64_MAX) {
        return false;
    }
    *out_dwh = value;
    return true;
}

static void write_little_endian(uint8_t *bytes, unsigned count, uint64_t value)
{
    for (unsigned i = 0; i < count; ++i) {
        bytes[i] = (uint8_t)(value & UINT8_MAX);
        value >>= 8;
    }
}

MeterEth14Fields meter_eth14_fields(const MeterSnapshot *snapshot)
{
    MeterEth14Fields fields;
    uint64_t charged = snapshot->charged_dwh / 100; /* 10 Wh/bit */
    uint64_t imported = snapshot->import_dwh / 10;  /* 1 Wh/bit */
    uint64_t exported = snapshot->export_dwh / 10;

    if (snapshot->phase == METER_V2G || snapshot->phase == METER_COMPENSATING) {
        charged = 0;
    }
    write_little_endian(fields.seq26, sizeof fields.seq26,
                        charged > UINT16_MAX ? UINT16_MAX : charged);
    write_little_endian(fields.seq34, sizeof fields.seq34,
                        imported > UINT32_MAX ? UINT32_MAX : imported);
    write_little_endian(fields.seq44, sizeof fields.seq44,
                        exported > UINT32_MAX ? UINT32_MAX : exported);
    return fields;
}
