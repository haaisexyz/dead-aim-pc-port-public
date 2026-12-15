/* US movie CSV timings in frames at 29.97 Hz. Match the sector, package name
   and original bytes before changing the read buffer. Never resize the CSV. */
static void subtitle_timings(uint32_t lba, uint32_t count, uint8_t *data)
{
    static const struct {
        uint32_t sector;
        unsigned offset;
        const char *name, *original, *corrected;
    } changes[] = {
        {258719, 498, "mv03.bin", "740,100,",  "730,85, "},
        {258719, 674, "mv03.bin", "1920,160,", "1920,75, "},
        {315380, 405, "mv04.bin", "1060,70,",  "1060,98,"},
        {450965, 422, "mv09.bin", "760,70,",   "760,59,"}
    };
    if (lba > 450965 || (uint64_t)lba + count <= 258719) return;
    for (size_t i=0; i<sizeof changes / sizeof changes[0]; ++i) {
        uint32_t index = changes[i].sector - lba;
        if (index >= count) continue;
        uint8_t *sector = data + (size_t)index * 2048;
        uint8_t *row = sector + changes[i].offset;
        size_t len = strlen(changes[i].original);
        if (!memcmp(sector,"fpk",4) && !memcmp(sector+64,changes[i].name,9) &&
            len == strlen(changes[i].corrected) && !memcmp(row,changes[i].original,len))
            memcpy(row,changes[i].corrected,len);
    }
}
