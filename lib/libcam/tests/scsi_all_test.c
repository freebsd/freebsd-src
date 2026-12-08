/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Advanced Micro Devices, Inc.
 */

/* Tests functions in sys/cam/scsi/scsi_all.h */

#include <sys/types.h>
#include <string.h>

#include <cam/cam.h>
#include <cam/cam_ccb.h>
#include <cam/scsi/scsi_all.h>

#include <atf-c.h>

ATF_TC_WITHOUT_HEAD(find_mode_page_6_bounds);
ATF_TC_BODY(find_mode_page_6_bounds, tc)
{
	uint8_t buf[24];
	struct scsi_mode_header_6 *hdr = (struct scsi_mode_header_6 *)buf;

	memset(buf, 0, sizeof(buf));

	/* One block descriptor, the common case. */
	hdr->blk_desc_len = 8;
	ATF_CHECK_EQ(&buf[12], find_mode_page_len_6(hdr, sizeof(buf), 12));

	/* No block descriptor. */
	hdr->blk_desc_len = 0;
	ATF_CHECK_EQ(&buf[4], find_mode_page_len_6(hdr, sizeof(buf), 12));

	/* The page is one byte short of fitting. */
	hdr->blk_desc_len = 9;
	ATF_CHECK_EQ(NULL, find_mode_page_len_6(hdr, sizeof(buf), 12));

	/* The page starts at the end of the buffer. */
	hdr->blk_desc_len = 20;
	ATF_CHECK_EQ(&buf[24], find_mode_page_len_6(hdr, sizeof(buf), 0));
	ATF_CHECK_EQ(NULL, find_mode_page_len_6(hdr, sizeof(buf), 1));

	/* The block descriptor alone runs off the end. */
	hdr->blk_desc_len = 255;
	ATF_CHECK_EQ(NULL, find_mode_page_len_6(hdr, sizeof(buf), 0));
	ATF_CHECK_EQ(NULL, find_mode_page_len_6(hdr, sizeof(buf), 12));
}

ATF_TC_WITHOUT_HEAD(find_mode_page_10_bounds);
ATF_TC_BODY(find_mode_page_10_bounds, tc)
{
	uint8_t buf[28];
	struct scsi_mode_header_10 *hdr = (struct scsi_mode_header_10 *)buf;

	memset(buf, 0, sizeof(buf));

	/* One block descriptor, the common case. */
	scsi_ulto2b(8, hdr->blk_desc_len);
	ATF_CHECK_EQ(&buf[16], find_mode_page_len_10(hdr, sizeof(buf), 12));

	/* No block descriptor. */
	scsi_ulto2b(0, hdr->blk_desc_len);
	ATF_CHECK_EQ(&buf[8], find_mode_page_len_10(hdr, sizeof(buf), 12));

	/* The page is one byte short of fitting. */
	scsi_ulto2b(9, hdr->blk_desc_len);
	ATF_CHECK_EQ(NULL, find_mode_page_len_10(hdr, sizeof(buf), 12));

	/* The block descriptor alone runs off the end. */
	scsi_ulto2b(65535, hdr->blk_desc_len);
	ATF_CHECK_EQ(NULL, find_mode_page_len_10(hdr, sizeof(buf), 0));
	ATF_CHECK_EQ(NULL, find_mode_page_len_10(hdr, sizeof(buf), 12));
}

ATF_TC_WITHOUT_HEAD(find_mode_page_unbounded);
ATF_TC_BODY(find_mode_page_unbounded, tc)
{
	uint8_t buf[24];
	struct scsi_mode_header_6 *hdr6 = (struct scsi_mode_header_6 *)buf;
	struct scsi_mode_header_10 *hdr10 = (struct scsi_mode_header_10 *)buf;

	/* The unbounded variants still return the offset, as before. */
	memset(buf, 0, sizeof(buf));
	hdr6->blk_desc_len = 255;
	ATF_CHECK_EQ(4 + 255, (uint8_t *)find_mode_page_6(hdr6) - buf);

	memset(buf, 0, sizeof(buf));
	scsi_ulto2b(65535, hdr10->blk_desc_len);
	ATF_CHECK_EQ(8 + 65535, (uint8_t *)find_mode_page_10(hdr10) - buf);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, find_mode_page_6_bounds);
	ATF_TP_ADD_TC(tp, find_mode_page_10_bounds);
	ATF_TP_ADD_TC(tp, find_mode_page_unbounded);

	return (atf_no_error());
}
