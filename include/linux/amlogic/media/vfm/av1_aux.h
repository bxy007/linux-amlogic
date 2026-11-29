/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _AMLOGIC_VFM_AV1_AUX_H
#define _AMLOGIC_VFM_AV1_AUX_H

#include <linux/string.h>
#include <linux/types.h>
#include <asm/unaligned.h>

#define AV1_AUX_HEADER_SIZE	8
#define AV1_AUX_CLL		0x11000000
#define AV1_AUX_MDCV		0x12000000
#define AV1_AUX_T35		0x14000000
#define AV1_AUX_TAG_MASK		0xffff0000

struct av1_aux_record {
	const u8 *data;
	const u8 *payload;
	u32 size;
	u32 type;
};

/* size includes firmware padding. Keep the original record for forwarding. */
static inline bool av1_aux_next(const u8 **data, u32 *remaining,
				struct av1_aux_record *record)
{
	u32 size;

	if (*remaining < AV1_AUX_HEADER_SIZE)
		return false;
	size = get_unaligned_be32(*data);
	if (size > *remaining - AV1_AUX_HEADER_SIZE)
		return false;
	record->data = *data;
	record->payload = *data + AV1_AUX_HEADER_SIZE;
	record->size = size;
	record->type = get_unaligned_be32(*data + 4);
	*data = record->payload + size;
	*remaining -= AV1_AUX_HEADER_SIZE + size;
	return true;
}

static inline u32 av1_aux_payload_size(const struct av1_aux_record *record)
{
	u32 padding = record->type & 0xffff;

	return padding <= record->size ? record->size - padding : 0;
}

static inline bool av1_aux_is_hdr10plus(const struct av1_aux_record *record)
{
	static const u8 signature[] = { 0xb5, 0, 0x3c, 0, 1, 4 };

	return (record->type & AV1_AUX_TAG_MASK) == AV1_AUX_T35 &&
		av1_aux_payload_size(record) > sizeof(signature) &&
		!memcmp(record->payload, signature, sizeof(signature));
}

static inline bool av1_aux_is_cuva(const struct av1_aux_record *record)
{
	const u8 *p = record->payload;
	u32 size = av1_aux_payload_size(record);

	if ((record->type & AV1_AUX_TAG_MASK) != AV1_AUX_T35 || size < 6)
		return false;
	return p[0] == 0x26 && p[1] == 0x00 && p[2] == 0x04 &&
	       p[3] == 0x00 && (p[4] == 0x05 || p[4] == 0x06);
}

static inline u32 av1_aux_dovi_rpu_size(const struct av1_aux_record *record)
{
	static const u8 signature[] = { 0xb5, 0, 0x3b, 0, 0, 8, 0, 0x37, 0xcd, 8 };
	const u8 *p = record->payload;
	u32 size = av1_aux_payload_size(record);
	u32 rpu_size;

	if ((record->type & AV1_AUX_TAG_MASK) != AV1_AUX_T35 ||
	    size < 12 || memcmp(p, signature, sizeof(signature)))
		return 0;
	if (p[11] & 0x10) {
		if (size < 13 || (p[12] & 8))
			return 0;
		rpu_size = 0x100 | ((p[11] & 0xf) << 4) | (p[12] >> 4);
		return rpu_size <= size - 13 ? rpu_size : 0;
	}
	rpu_size = ((p[10] & 0x1f) << 3) | (p[11] >> 5);
	return rpu_size <= size - 12 ? rpu_size : 0;
}

#endif
