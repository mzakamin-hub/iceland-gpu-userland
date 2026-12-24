/* SPDX-License-Identifier: MIT */
/*
 * compat_policy.h -- Pure-C, zero-Foundation, zero-heap policy helpers shared
 * between compat/AppleAuthStoreCompat.mm and host ASan+UBSan unit tests.
 *
 * Covers:
 *   1. Launchd disabled.plist parser (both XML plist and Apple bplist00) +
 *      effective FairPlay daemon presence & non-SEP hardware availability evaluation.
 *   2. Process role classifiers (fp_guard_only, icloud_kc_only, store_proc,
 *      needs_kc_compat).
 */
#ifndef UNIXNU_APPLE_AUTH_STORE_COMPAT_POLICY_H
#define UNIXNU_APPLE_AUTH_STORE_COMPAT_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__clang__) || defined(__GNUC__)
#define RW_COMPAT_UNUSED __attribute__((unused))
#else
#define RW_COMPAT_UNUSED
#endif

#define RW_LAUNCHD_DISABLED_PLIST_PATH      "/private/var/db/com.apple.xpc.launchd/disabled.plist"
#define RW_LAUNCHD_DISABLED_PLIST_MAX_BYTES (256u * 1024u)

/* ============================================================================
 * Launchd disabled.plist Parser (XML plist + Apple bplist00, zero heap)
 * ============================================================================ */

static inline bool
rw_plist_is_ws(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline size_t
rw_plist_skip_ws_and_comments(const uint8_t *buf, size_t len, size_t pos)
{
	while (pos < len) {
		if (rw_plist_is_ws(buf[pos])) {
			pos++;
			continue;
		}
		if (pos + 4u <= len && memcmp(buf + pos, "<!--", 4u) == 0) {
			pos += 4u;
			while (pos + 3u <= len && memcmp(buf + pos, "-->", 3u) != 0) {
				pos++;
			}
			if (pos + 3u <= len) {
				pos += 3u;
				continue;
			}
			return len;
		}
		break;
	}
	return pos;
}

static inline bool
rw_plist_match_lit(const uint8_t *buf, size_t len, size_t pos, const char *lit, size_t lit_len)
{
	return pos <= len && lit_len <= (len - pos) && memcmp(buf + pos, lit, lit_len) == 0;
}

/*
 * Parse a <true/>, <true />, <true></true>, <false/>, <false />, or <false></false>
 * XML value starting at buf[pos]. Returns 1 for true, 0 for false, -1 otherwise.
 * Advances *next_pos past the parsed token when returning >= 0.
 */
static inline int
rw_plist_parse_xml_bool(const uint8_t *buf, size_t len, size_t pos, size_t *next_pos)
{
	int val = -1;
	size_t p = pos;
	if (rw_plist_match_lit(buf, len, p, "<true", 5u)) {
		val = 1;
		p += 5u;
	} else if (rw_plist_match_lit(buf, len, p, "<false", 6u)) {
		val = 0;
		p += 6u;
	} else {
		return -1;
	}
	while (p < len && rw_plist_is_ws(buf[p])) {
		p++;
	}
	if (rw_plist_match_lit(buf, len, p, "/>", 2u)) {
		if (next_pos != NULL) *next_pos = p + 2u;
		return val;
	}
	if (p < len && buf[p] == '>') {
		p++;
		p = rw_plist_skip_ws_and_comments(buf, len, p);
		const char *close_tag = (val == 1) ? "</true>" : "</false>";
		size_t close_len = (val == 1) ? 7u : 8u;
		if (rw_plist_match_lit(buf, len, p, close_tag, close_len)) {
			if (next_pos != NULL) *next_pos = p + close_len;
			return val;
		}
	}
	return -1;
}

/*
 * Parse top-level <dict> entries in an XML launchd disabled.plist.
 * Returns:
 *    1 if `label` maps to <true/> (disabled)
 *    0 if `label` maps to <false/> (explicitly enabled)
 *   -1 if `label` is absent or XML is malformed
 * On duplicate keys, the last occurrence wins (matching CFPropertyList).
 */
static inline RW_COMPAT_UNUSED int
rw_launchd_disabled_xml_label_state(const uint8_t *buf, size_t len, const char *label)
{
	if (buf == NULL || len == 0u || label == NULL || label[0] == '\0') {
		return -1;
	}
	size_t label_len = strlen(label);
	int result = -1;
	int container_depth = 0;
	size_t pos = 0u;

	while (pos < len) {
		if (buf[pos] != '<') {
			pos++;
			continue;
		}
		if (rw_plist_match_lit(buf, len, pos, "<!--", 4u)) {
			pos = rw_plist_skip_ws_and_comments(buf, len, pos);
			continue;
		}
		if (rw_plist_match_lit(buf, len, pos, "<?", 2u) ||
		    rw_plist_match_lit(buf, len, pos, "<!", 2u)) {
			pos += 2u;
			while (pos < len && buf[pos] != '>') {
				pos++;
			}
			if (pos < len) pos++;
			continue;
		}
		if (rw_plist_match_lit(buf, len, pos, "<dict", 5u) &&
		    pos + 5u < len && (buf[pos + 5u] == '>' || buf[pos + 5u] == '/' || rw_plist_is_ws(buf[pos + 5u]))) {
			size_t q = pos + 5u;
			while (q < len && buf[q] != '>') q++;
			if (q >= len) break;
			bool self_close = (q > pos + 5u && buf[q - 1u] == '/');
			if (!self_close) {
				container_depth++;
			}
			pos = q + 1u;
			continue;
		}
		if (rw_plist_match_lit(buf, len, pos, "</dict>", 7u)) {
			if (container_depth > 0) container_depth--;
			pos += 7u;
			continue;
		}
		if (rw_plist_match_lit(buf, len, pos, "<array", 6u) &&
		    pos + 6u < len && (buf[pos + 6u] == '>' || buf[pos + 6u] == '/' || rw_plist_is_ws(buf[pos + 6u]))) {
			size_t q = pos + 6u;
			while (q < len && buf[q] != '>') q++;
			if (q >= len) break;
			bool self_close = (q > pos + 6u && buf[q - 1u] == '/');
			if (!self_close) {
				container_depth++;
			}
			pos = q + 1u;
			continue;
		}
		if (rw_plist_match_lit(buf, len, pos, "</array>", 8u)) {
			if (container_depth > 0) container_depth--;
			pos += 8u;
			continue;
		}
		if (container_depth == 1 && rw_plist_match_lit(buf, len, pos, "<key>", 5u)) {
			size_t kstart = pos + 5u;
			size_t kend = kstart;
			while (kend < len && !rw_plist_match_lit(buf, len, kend, "</key>", 6u)) {
				if (buf[kend] == '<') {
					kend = len;
					break;
				}
				kend++;
			}
			if (kend >= len) {
				break;
			}
			size_t after_key = rw_plist_skip_ws_and_comments(buf, len, kend + 6u);
			if ((kend - kstart) == label_len && memcmp(buf + kstart, label, label_len) == 0) {
				size_t next_p = after_key;
				int bval = rw_plist_parse_xml_bool(buf, len, after_key, &next_p);
				if (bval >= 0) {
					result = bval;
					pos = next_p;
					continue;
				}
			}
			pos = after_key;
			continue;
		}
		pos++;
	}
	return result;
}

static inline uint64_t
rw_bplist_rd_be(const uint8_t *p, size_t nbytes)
{
	uint64_t v = 0ULL;
	for (size_t i = 0u; i < nbytes; i++) {
		v = (v << 8) | (uint64_t)p[i];
	}
	return v;
}

static inline bool
rw_bplist_read_len(const uint8_t *buf, size_t len, size_t obj_off,
    uint8_t *marker_out, uint64_t *count_out, size_t *payload_off_out)
{
	if (obj_off >= len) {
		return false;
	}
	uint8_t m = buf[obj_off];
	uint64_t cnt = (uint64_t)(m & 0x0fu);
	size_t p = obj_off + 1u;
	if (cnt == 0x0fu) {
		if (p >= len) return false;
		uint8_t im = buf[p++];
		if ((im & 0xf0u) != 0x10u) return false;
		uint8_t pow2 = (uint8_t)(im & 0x0fu);
		if (pow2 > 3u) return false;
		size_t ibytes = (size_t)1u << pow2;
		if (ibytes > len - p) return false;
		cnt = rw_bplist_rd_be(buf + p, ibytes);
		p += ibytes;
	}
	*marker_out = m;
	*count_out = cnt;
	*payload_off_out = p;
	return true;
}

static inline bool
rw_bplist_obj_offset(const uint8_t *buf, size_t off_table_off, uint64_t num_objects,
    size_t off_size, uint64_t idx, size_t *out_off)
{
	if (idx >= num_objects) {
		return false;
	}
	uint64_t pos = (uint64_t)off_table_off + idx * (uint64_t)off_size;
	uint64_t off = rw_bplist_rd_be(buf + (size_t)pos, off_size);
	if (off < 8ULL || off >= (uint64_t)off_table_off) {
		return false;
	}
	*out_off = (size_t)off;
	return true;
}

/*
 * Parse top-level dictionary entries in an Apple binary plist ("bplist00").
 * Returns 1 (true/disabled), 0 (false/enabled), or -1 (absent/invalid).
 */
static inline RW_COMPAT_UNUSED int
rw_launchd_disabled_bplist_label_state(const uint8_t *buf, size_t len, const char *label)
{
	if (buf == NULL || len < 40u || label == NULL || label[0] == '\0') {
		return -1;
	}
	if (memcmp(buf, "bplist00", 8u) != 0) {
		return -1;
	}
	const uint8_t *tr = buf + (len - 32u);
	size_t off_size = (size_t)tr[6];
	size_t ref_size = (size_t)tr[7];
	if ((off_size != 1u && off_size != 2u && off_size != 4u && off_size != 8u) ||
	    (ref_size != 1u && ref_size != 2u && ref_size != 4u && ref_size != 8u)) {
		return -1;
	}
	uint64_t num_objects = rw_bplist_rd_be(tr + 8u, 8u);
	uint64_t top_object = rw_bplist_rd_be(tr + 16u, 8u);
	uint64_t off_table_off = rw_bplist_rd_be(tr + 24u, 8u);
	if (num_objects == 0ULL || top_object >= num_objects) {
		return -1;
	}
	if (off_table_off < 8ULL || off_table_off > (uint64_t)(len - 32u)) {
		return -1;
	}
	uint64_t table_avail = (uint64_t)(len - 32u) - off_table_off;
	if (num_objects > table_avail / (uint64_t)off_size) {
		return -1;
	}

	size_t top_off = 0u;
	if (!rw_bplist_obj_offset(buf, (size_t)off_table_off, num_objects, off_size, top_object, &top_off)) {
		return -1;
	}
	uint8_t top_marker = 0u;
	uint64_t pair_count = 0ULL;
	size_t pairs_off = 0u;
	if (!rw_bplist_read_len(buf, (size_t)off_table_off, top_off, &top_marker, &pair_count, &pairs_off)) {
		return -1;
	}
	if ((top_marker & 0xf0u) != 0xd0u) {
		return -1;
	}
	if (pair_count > num_objects ||
	    pair_count > ((uint64_t)((size_t)off_table_off - pairs_off) / (2ULL * (uint64_t)ref_size))) {
		return -1;
	}

	size_t label_len = strlen(label);
	size_t vals_off = pairs_off + (size_t)pair_count * ref_size;
	int result = -1;

	for (uint64_t i = 0ULL; i < pair_count; i++) {
		uint64_t key_ref = rw_bplist_rd_be(buf + pairs_off + (size_t)i * ref_size, ref_size);
		uint64_t val_ref = rw_bplist_rd_be(buf + vals_off + (size_t)i * ref_size, ref_size);
		size_t key_off = 0u;
		size_t val_off = 0u;
		if (!rw_bplist_obj_offset(buf, (size_t)off_table_off, num_objects, off_size, key_ref, &key_off) ||
		    !rw_bplist_obj_offset(buf, (size_t)off_table_off, num_objects, off_size, val_ref, &val_off)) {
			return -1;
		}
		uint8_t km = 0u;
		uint64_t klen = 0ULL;
		size_t kpayload = 0u;
		if (!rw_bplist_read_len(buf, (size_t)off_table_off, key_off, &km, &klen, &kpayload)) {
			return -1;
		}
		bool matched = false;
		if ((km & 0xf0u) == 0x50u) {
			/* ASCII string */
			if (klen == (uint64_t)label_len &&
			    klen <= (uint64_t)((size_t)off_table_off - kpayload) &&
			    memcmp(buf + kpayload, label, label_len) == 0) {
				matched = true;
			}
		} else if ((km & 0xf0u) == 0x60u) {
			/* UTF-16BE string */
			if (klen == (uint64_t)label_len &&
			    klen <= (uint64_t)((size_t)off_table_off - kpayload) / 2ULL) {
				matched = true;
				for (size_t j = 0u; j < label_len; j++) {
					if (buf[kpayload + j * 2u] != 0u ||
					    buf[kpayload + j * 2u + 1u] != (uint8_t)label[j]) {
						matched = false;
						break;
					}
				}
			}
		}
		if (matched) {
			uint8_t vm = buf[val_off];
			if (vm == 0x09u) {
				result = 1;
			} else if (vm == 0x08u) {
				result = 0;
			}
		}
	}
	return result;
}

static inline RW_COMPAT_UNUSED int
rw_launchd_disabled_plist_label_state(const uint8_t *buf, size_t len, const char *label)
{
	if (buf == NULL || len == 0u || label == NULL || label[0] == '\0') {
		return -1;
	}
	if (len >= 8u && memcmp(buf, "bplist00", 8u) == 0) {
		return rw_launchd_disabled_bplist_label_state(buf, len, label);
	}
	return rw_launchd_disabled_xml_label_state(buf, len, label);
}

/*
 * Return true iff at least one FairPlay LaunchDaemon plist exists on disk AND
 * is NOT explicitly disabled (<true/>) in launchd's disabled.plist.
 * When all present FairPlay plists are disabled in disabled.plist (as on
 * read-only APFS with BootWatchdogPolicy lite=1), returns false so
 * install_fp_ipc_hooks() activates cleanly.
 */
static inline RW_COMPAT_UNUSED bool
rw_fp_daemons_effective_present(
    const bool *plist_exists,
    const char *const *labels,
    size_t count,
    const uint8_t *disabled_buf,
    size_t disabled_len)
{
	if (plist_exists == NULL || labels == NULL || count == 0u) {
		return false;
	}
	for (size_t i = 0u; i < count; i++) {
		if (!plist_exists[i]) {
			continue;
		}
		if (disabled_buf != NULL && disabled_len > 0u && labels[i] != NULL) {
			if (rw_launchd_disabled_plist_label_state(disabled_buf, disabled_len, labels[i]) == 1) {
				continue;
			}
		}
		return true;
	}
	return false;
}

/*
 * Tri-state IOKit hardware SEP + FairPlayIOKit probe result:
 *   RW_FP_HW_PROBE_INDETERMINATE (-1): IOKit unavailable/unreachable; fall back to disk/plist checks.
 *   RW_FP_HW_PROBE_ABSENT         (0): IOKit reachable and AppleSEPManager or FairPlayIOKit is absent.
 *   RW_FP_HW_PROBE_PRESENT        (1): Both AppleSEPManager and FairPlayIOKit are registered.
 */
typedef enum {
	RW_FP_HW_PROBE_INDETERMINATE = -1,
	RW_FP_HW_PROBE_ABSENT = 0,
	RW_FP_HW_PROBE_PRESENT = 1,
} rw_fp_hw_probe_t;

/*
 * Classify hardware SEP + FairPlayIOKit availability from tri-state IOKit service
 * lookup results (1=present, 0=absent, -1=lookup/alloc error). Requires IOResources
 * reachability before treating a 0 match as genuine hardware absence so an
 * unreachable IOKit registry cannot misclassify real Apple SEP hardware.
 */
static inline RW_COMPAT_UNUSED rw_fp_hw_probe_t
rw_fp_classify_hw_iokit(int has_io_resources, int has_sep_manager, int has_fairplay_iokit)
{
	if (has_io_resources <= 0) {
		return RW_FP_HW_PROBE_INDETERMINATE;
	}
	if (has_sep_manager < 0) {
		return RW_FP_HW_PROBE_INDETERMINATE;
	}
	if (has_sep_manager == 0) {
		return RW_FP_HW_PROBE_ABSENT;
	}
	if (has_fairplay_iokit < 0) {
		return RW_FP_HW_PROBE_INDETERMINATE;
	}
	return has_fairplay_iokit > 0 ? RW_FP_HW_PROBE_PRESENT : RW_FP_HW_PROBE_ABSENT;
}

/*
 * Evaluate whether native Apple fairplayd is effectively available:
 *   1. UNIXNU_FP_INTERPOSE=1 -> false (explicit software FairPlay interpose active).
 *   2. hw_probe == RW_FP_HW_PROBE_ABSENT -> false (non-SEP / non-FairPlayIOKit board;
 *      keeps FairPlay IPC guards active even when booted with unixnu-fp-pager=0 or
 *      when fairplayd.H2 is disabled via kernel launch policy instead of disabled.plist).
 *   3. has_unixnu_fp_dev == true -> false (software FairPlay kernel pager device present).
 *   4. Otherwise (genuine Apple SEP + FairPlayIOKit hardware, or indeterminate IOKit
 *      probe without /dev/unixnu_fp), defer to LaunchDaemon plist + disabled.plist check.
 */
static inline RW_COMPAT_UNUSED bool
rw_fp_native_daemon_available(
    const char *fp_interpose_env,
    rw_fp_hw_probe_t hw_probe,
    bool has_unixnu_fp_dev,
    bool plist_effective_present)
{
	if (fp_interpose_env != NULL && fp_interpose_env[0] == '1') {
		return false;
	}
	if (hw_probe == RW_FP_HW_PROBE_ABSENT) {
		return false;
	}
	if (has_unixnu_fp_dev) {
		return false;
	}
	return plist_effective_present;
}

/* ============================================================================
 * Process Role Classifiers (Single Source of Truth)
 * ============================================================================ */

static inline RW_COMPAT_UNUSED bool
rw_proc_is_fp_guard_only(const char *proc)
{
	static const char *const k_procs[] = {
		"itunescloudd",
		"amsondevicestoraged",
		"adprivacyd",
		"promotedcontentd",
		"absd",
		"Music",
		"MobileStore",
		"Podcasts",
		"TV",
		"Books",
		"musicd",
		"atc",
		"videosubscriptionsd",
		"askpermissiond",
		"Spotlight",
	};
	if (proc == NULL || proc[0] == '\0') {
		return false;
	}
	for (size_t i = 0u; i < sizeof(k_procs) / sizeof(k_procs[0]); i++) {
		if (strcmp(proc, k_procs[i]) == 0) {
			return true;
		}
	}
	return false;
}

/*
 * Stage 2B/2C Tier-1 non-ADP iCloud, PCS MasterKey, and Passwords processes
 * requiring ONLY akpu->cku keychain compat (plus cloudd persona/C2 hooks for
 * cloudd; zero AppStore/Mescal/FairPlay/Anisette/VFX/rehook overhead).
 */
static inline RW_COMPAT_UNUSED bool
rw_proc_is_icloud_kc_only(const char *proc)
{
	static const char *const k_procs[] = {
		"cloudd",
		"bird",
		"cloudphotod",
		"photolibraryd",
		"dataaccessd",
		"calaccessd",
		"com.apple.sbd",
		"ProtectedCloudKeySyncing",
		"ckdiscretionaryd",
		"fileproviderd",
		"identityservicesd",
		"imagent",
		"Passwords",
	};
	if (proc == NULL || proc[0] == '\0') {
		return false;
	}
	for (size_t i = 0u; i < sizeof(k_procs) / sizeof(k_procs[0]); i++) {
		if (strcmp(proc, k_procs[i]) == 0) {
			return true;
		}
	}
	return false;
}

static inline RW_COMPAT_UNUSED bool
rw_proc_is_store_proc(const char *proc)
{
	static const char *const k_procs[] = {
		"AppStore",
		"App Store",
		"accountsd",
		"appstored",
		"appstoreagent",
		"storedownloadd",
		"storeaccountd",
		"commerce",
		"amsaccountsd",
		"amsengagementd",
		"storekitd",
		"jetpackassetd",
		"itunesstored",
	};
	if (proc == NULL || proc[0] == '\0') {
		return false;
	}
	for (size_t i = 0u; i < sizeof(k_procs) / sizeof(k_procs[0]); i++) {
		if (strcmp(proc, k_procs[i]) == 0) {
			return true;
		}
	}
	return false;
}

static inline RW_COMPAT_UNUSED bool
rw_proc_needs_kc_compat(const char *proc)
{
	static const char *const k_procs[] = {
		"akd",
		"accountsd",
		"appleaccountd",
		"AppStore",
		"App Store",
		"Preferences",
		"System Settings",
		"com.apple.preferences.AppleIDSettings.remoteservice",
		"com.apple.AppleIDSettings.extension",
		"Family",
		"Setup",
		"Setup Assistant",
		"FollowUpUI",
		"PurpleBuddy",
		"ind",
		"familycircled",
		"itunesstored",
		"appstored",
		"appstoreagent",
		"storedownloadd",
		"storeaccountd",
		"commerce",
		"amsaccountsd",
		"amsengagementd",
		"storekitd",
		"cdpd",
		"apsd",
	};
	if (proc == NULL || proc[0] == '\0') {
		return false;
	}
	if (rw_proc_is_icloud_kc_only(proc)) {
		return true;
	}
	for (size_t i = 0u; i < sizeof(k_procs) / sizeof(k_procs[0]); i++) {
		if (strcmp(proc, k_procs[i]) == 0) {
			return true;
		}
	}
	return false;
}

#ifdef __cplusplus
}
#endif

#endif /* UNIXNU_APPLE_AUTH_STORE_COMPAT_POLICY_H */
