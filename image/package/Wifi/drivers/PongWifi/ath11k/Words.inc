/* Sentences of a stopped firmware about the failed check: "Asserted in <file>:
 * <file number>, line#<n>" and the like, at most eight different ones. The
 * patterns they are made from (with %) are in its memory too and are left out,
 * as is everything else: the memory also holds keys and names. Looks at n
 * bytes for sentences that begin in the first `starts`. */
static unsigned firmware_words(const u8 *p, u32 n, u32 starts, unsigned said)
{
    static const char *const begin[] = { "Asserted in", "Assertion failed: ", "PHY M3 Assert for PHY: ", "PHY Assert" };
    static u32 told[8];
    char line[120];
    for (u32 i = 0; i < starts && i + 12 <= n && said < ARRAY_SIZE(told); i++) {
        if ((p[i] != 'A' || p[i + 1] != 's') && (p[i] != 'P' || p[i + 1] != 'H')) continue;
        unsigned k = 0;
        while (k < ARRAY_SIZE(begin) && (n - i < strlen(begin[k]) || memcmp(p + i, begin[k], strlen(begin[k])))) k++;
        if (k == ARRAY_SIZE(begin)) continue;
        unsigned at = 0, pattern = 0; u32 sum = 0;
        while (at < sizeof line - 1 && i + at < n && p[i + at] >= 32 && p[i + at] < 127) {
            pattern |= p[i + at] == '%';
            sum = sum * 33 + p[i + at]; line[at] = p[i + at]; at++;
        }
        line[at] = 0;
        unsigned before = 0;
        while (before < said && told[before] != sum) before++;
        if (!pattern && before == said) { told[said++] = sum; lx_log(3, "firmware says: %s", line); }
        i += at - 1;
    }
    return said;
}
