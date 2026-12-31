#include "titles.h"

#include <stdlib.h>
#include <string.h>

#include "platform.h"

#define CACHE_LIMIT 512u

typedef struct {
    uint64_t applicationId;
    const char* name;
} KnownTitle;

// Mostly Nintendo Switch and Switch 2 exclusives, from
// https://switchbrew.org/wiki/Title_list/Games,
// https://switchbrew.org/wiki/Switch_2:_Title_list/Games and
// https://github.com/blawar/titledb.
static const KnownTitle g_known[] = {
    // Nintendo Switch 2
    {0x040003901FBC2000ull, "Survival Kids"},
    {0x0400245021D2C000ull, "Yoshi and the Mysterious Book"},
    {0x040029A01D3E0000ull, "Nintendo GameCube – Nintendo Classics"},
    {0x0400380020056000ull, "Splatoon Raiders"},
    {0x04003AD02923E000ull, "Hyrule Warriors: Age of Calamity – Definitive Edition"},
    {0x04003F40232DE000ull, "Hyrule Warriors: Age of Imprisonment"},
    {0x040041601D83A000ull, "Drag x Drive"},
    {0x040041E0212AE000ull, "Fast Fusion"},
    {0x0400486024DEC000ull, "The Legend of Zelda: Ocarina of Time"},
    {0x040052E01D3DA000ull, "Nintendo GameCube – Nintendo Classics"},
    {0x040057C02159A000ull, "Nintendo Switch 2 Welcome Tour"},
    {0x040074A01BF12000ull, "Donkey Kong Bananza"},
    {0x040077201BE50000ull, "Kirby Air Riders"},
    {0x04007EF01F8AE000ull, "Fire Emblem: Fortune's Weave"},
    {0x04008E001F098000ull, "Nintendo Switch Sports Resort"},
    {0x0400A3A01EE4C000ull, "Pokémon Pokopia"},
    {0x0400A4802437E000ull, "Drag x Drive: Global Jam"},
    {0x0400BED027B42000ull, "Star Fox Demo"},
    {0x0400C3F00006E000ull, "Mario Kart World"},
    {0x0400D4201C6EA000ull, "Mario Tennis Fever"},
    {0x0400E88025B1A000ull, "Star Fox"},
    // Nintendo Switch
    {0x0100000000010000ull, "Super Mario Odyssey"},
    {0x0100000011D90000ull, "Pokémon Brilliant Diamond"},
    {0x01000320000CC000ull, "1-2-Switch"},
    {0x010003F003A34000ull, "Pokémon: Let's Go, Pikachu!"},
    {0x0100073011382000ull, "Fitness Boxing 2: Rhythm & Exercise"},
    {0x010007500F27C000ull, "Detective Pikachu Returns"},
    {0x010008900705C000ull, "Dragon Quest Builders"},
    {0x010008C01E742000ull, "Pokémon Friends"},
    {0x01000B900D8B0000ull, "Cadence of Hyrule: Crypt of the NecroDancer Featuring The Legend of Zelda"},
    {0x010012101468C000ull, "Metroid Prime Remastered"},
    {0x010012F017576000ull, "Game Boy Advance – Nintendo Switch Online"},
    {0x010015100B514000ull, "Super Mario Bros. Wonder"},
    {0x0100152000022000ull, "Mario Kart 8 Deluxe"},
    {0x010015F008C54000ull, "Pokémon HOME"},
    {0x010018300D006000ull, "BOXBOY! + BOXGIRL!"},
    {0x0100187003A36000ull, "Pokémon: Let's Go, Eevee!"},
    {0x010018E011D92000ull, "Pokémon Shining Pearl"},
    {0x010019401051C000ull, "Mario Strikers: Battle League"},
    {0x010019A01E2F2000ull, "Metroid Prime 4: Beyond"},
    {0x01001E9003502000ull, "Nintendo Labo Toy-Con 03: Vehicle Kit"},
    {0x01001F5010DFA000ull, "Pokémon Legends: Arceus"},
    {0x010020101F804000ull, "Fitness Boxing 3: Your Personal Trainer"},
    {0x0100227010460000ull, "Kirby Fighters 2"},
    {0x0100277011F1A000ull, "Super Mario Bros. 35"},
    {0x010028600EBDA000ull, "Super Mario 3D World + Bowser's Fury"},
    {0x01002B00111A2000ull, "Hyrule Warriors: Age of Calamity"},
    {0x01002B5023434000ull, "Pokémon LeafGreen Version (Spanish)"},
    {0x01002DA013484000ull, "The Legend of Zelda: Skyward Sword HD"},
    {0x01002FF008C24000ull, "Ring Fit Adventure"},
    {0x0100300012F2A000ull, "Advance Wars 1+2: Re-Boot Camp"},
    {0x010033F0126F4000ull, "Famicom Detective Club: The Missing Heir"},
    {0x010034D02340E000ull, "Pokémon LeafGreen Version (English)"},
    {0x010036B0034E4000ull, "Super Mario Party"},
    {0x01003BC0000A0000ull, "Splatoon 2"},
    {0x01003D200BAA2000ull, "Pokémon Mystery Dungeon: Rescue Team DX"},
    {0x01003DA010E8A000ull, "Miitopia"},
    {0x01003FB00C5A8000ull, "Super Kirby Clash"},
    {0x010040600C5CE000ull, "Tetris 99"},
    {0x010042000A986000ull, "DRAGON QUEST BUILDERS 2"},
    {0x0100453019AA8000ull, "Xenoblade Chronicles X: Definitive Edition"},
    {0x010045B018EC2000ull, "WarioWare: Move It!"},
    {0x010047700D540000ull, "Clubhouse Games: 51 Worldwide Classics"},
    {0x010048701995E000ull, "Luigi's Mansion 2 HD"},
    {0x010049900F546000ull, "Super Mario 3D All-Stars"},
    {0x01004A4010FEA000ull, "Bayonetta 3"},
    {0x01004B3023412000ull, "Pokémon FireRed Version (French)"},
    {0x01004D300C5AE000ull, "Kirby and the Forgotten Land"},
    {0x010051F0207B2000ull, "Tomodachi Life: Living the Dream"},
    {0x0100554023408000ull, "Pokémon FireRed Version (English)"},
    {0x010055D009F78000ull, "Fire Emblem: Three Houses"},
    {0x0100563010E0C000ull, "WarioWare: Get It Together!"},
    {0x01005B7008C52000ull, "Pokémon Champions"},
    {0x01005D100807A000ull, "Pokémon Quest"},
    {0x01006000040C2000ull, "Yoshi's Crafted World"},
    {0x010060700AC50000ull, "MARVEL ULTIMATE ALLIANCE 3: The Black Order"},
    {0x0100620012D6E000ull, "Big Brain Academy: Brain vs. Brain"},
    {0x010067300059A000ull, "Mario + Rabbids Kingdom Battle"},
    {0x010067B017588000ull, "Endless Ocean Luminous"},
    {0x01006A800016E000ull, "Super Smash Bros. Ultimate"},
    {0x01006B5012B32000ull, "Part Time UFO"},
    {0x01006B601380E000ull, "Kirby's Return to Dream Land Deluxe"},
    {0x01006BB00C6F0000ull, "The Legend of Zelda: Link's Awakening"},
    {0x01006D0017F7A000ull, "Mario & Luigi: Brothership"},
    {0x01006DC010326000ull, "BRAVELY DEFAULT II"},
    {0x01006F8002326000ull, "Animal Crossing: New Horizons"},
    {0x01006F900BF8E000ull, "Everybody 1-2-Switch!"},
    {0x01006FE013472000ull, "Mario Party Superstars"},
    {0x0100704000B3A000ull, "Snipperclips"},
    {0x010071F0143EA000ull, "Fire Emblem Warriors: Three Hopes"},
    {0x010072400E04A000ull, "Pokémon Café ReMix"},
    {0x01007300020FA000ull, "ASTRAL CHAIN"},
    {0x01007330027EE000ull, "Ultra Street Fighter II: The Final Challengers"},
    {0x010074F013262000ull, "Xenoblade Chronicles 3"},
    {0x010076F0049A2000ull, "Bayonetta"},
    {0x0100770008DD8000ull, "Monster Hunter Generations Ultimate"},
    {0x01007960049A0000ull, "Bayonetta 2"},
    {0x01007A3009184000ull, "Princess Peach: Showtime!"},
    {0x01007E3006DDA000ull, "Kirby Star Allies"},
    {0x01007EF00011E000ull, "The Legend of Zelda: Breath of the Wild"},
    {0x010087C02342E000ull, "Pokémon LeafGreen Version (French)"},
    {0x01008CF01BAAC000ull, "The Legend of Zelda: Echoes of Wisdom"},
    {0x01008D300C50C000ull, "Super Nintendo Entertainment System – Nintendo Switch Online"},
    {0x01008DB008C2C000ull, "Pokémon Shield"},
    {0x01008E20047DC000ull, "Snipperclips Plus"},
    {0x01008F6008C5E000ull, "Pokémon Violet"},
    {0x010093801237C000ull, "Metroid Dread"},
    {0x0100939011ED4000ull, "Pokémon UNITE"},
    {0x01009510001CA000ull, "Fast RMX"},
    {0x010095A004040000ull, "Flip Wars"},
    {0x0100965017338000ull, "Super Mario Party Jamboree"},
    {0x010099C022B96000ull, "Super Mario Galaxy"},
    {0x01009AB0034E0000ull, "Nintendo Labo Toy-Con 02: Robot Kit"},
    {0x01009B500007C000ull, "ARMS"},
    {0x01009B90006DC000ull, "Super Mario Maker 2"},
    {0x01009BF0072D4000ull, "Captain Toad: Treasure Tracker"},
    {0x01009D901BC56000ull, "Donkey Kong Country Returns HD"},
    {0x0100A12011CC8000ull, "Fire Emblem: Shadow Dragon & the Blade of Light"},
    {0x0100A3900C3E2000ull, "Paper Mario: The Origami King"},
    {0x0100A3D008C5C000ull, "Pokémon Scarlet"},
    {0x0100A6301214E000ull, "Fire Emblem Engage"},
    {0x0100A8E016236000ull, "Kirby's Dream Buffet"},
    {0x0100A9400C9C2000ull, "Tokyo Mirage Sessions #FE Encore"},
    {0x0100A9501759E000ull, "Emio – The Smiling Man: Famicom Detective Club"},
    {0x0100AA400A238000ull, "The Stretchers"},
    {0x0100AA80194B0000ull, "Pikmin 1"},
    {0x0100ABF008968000ull, "Pokémon Sword"},
    {0x0100AD10185F8000ull, "Nintendo World Championships: NES Edition"},
    {0x0100AE00096EA000ull, "Hyrule Warriors: Definitive Edition"},
    {0x0100B0500FE4E000ull, "Good Job!"},
    {0x0100B3C014BDA000ull, "SEGA Genesis – Nintendo Switch Online"},
    {0x0100B3F000BE2000ull, "Pokkén Tournament DX"},
    {0x0100B4E00444C000ull, "Family Computer – Nintendo Switch Online"},
    {0x0100B6400CA56000ull, "DAEMON X MACHINA"},
    {0x0100B7C00933A000ull, "Pikmin 4"},
    {0x0100B99019412000ull, "Mario vs. Donkey Kong"},
    {0x0100B9C012706000ull, "Jump Rope Challenge"},
    {0x0100BBF0027EC000ull, "Ultra Street Fighter II: The Final Challengers"},
    {0x0100BC0018138000ull, "Super Mario RPG"},
    {0x0100BDE00862A000ull, "Mario Tennis Aces"},
    {0x0100BFC01D976000ull, "Virtual Boy – Nintendo Classics"},
    {0x0100C1500B82E000ull, "The World Ends with You: Final Remix"},
    {0x0100C1800A9B6000ull, "Go Vacation"},
    {0x0100C1F0051B6000ull, "Donkey Kong Country: Tropical Freeze"},
    {0x0100C2500FC20000ull, "Splatoon 3"},
    {0x0100C4B0034B2000ull, "Nintendo Labo Toy-Con 01: Variety Kit"},
    {0x0100C62011050000ull, "Game Boy – Nintendo Switch Online"},
    {0x0100C9A00ECE6000ull, "Nintendo 64 – Nintendo Switch Online"},
    {0x0100C9C00E25C000ull, "Mario Golf: Super Rush"},
    {0x0100C9F009F7A000ull, "Xenoblade Chronicles 2: Torna ~ The Golden Country"},
    {0x0100CB9018F5A000ull, "Another Code: Recollection"},
    {0x0100CCF019C8C000ull, "F-ZERO 99"},
    {0x0100CF801776C000ull, "LIVE A LIVE"},
    {0x0100D2F00D5C0000ull, "Nintendo Switch Sports"},
    {0x0100D670126F6000ull, "Famicom Detective Club: The Girl Who Stands Behind"},
    {0x0100D680194B2000ull, "Pikmin 2"},
    {0x0100D870045B6000ull, "Nintendo Entertainment System – Nintendo Switch Online"},
    {0x0100D9F01D474000ull, "Rhythm Heaven Groove"},
    {0x0100DCA0064A6000ull, "Luigi's Mansion 3"},
    {0x0100DDD0085A4000ull, "Sushi Striker: The Way of Sushido"},
    {0x0100E0601C632000ull, "Nintendo 64 – Nintendo Classics: MATURE 17+"},
    {0x0100E7300AAD4000ull, "Fitness Boxing"},
    {0x0100E95004038000ull, "Xenoblade Chronicles 2"},
    {0x0100EA80032EA000ull, "New Super Mario Bros. U Deluxe"},
    {0x0100EB702342C000ull, "Pokémon FireRed Version (Spanish)"},
    {0x0100ECD018EBE000ull, "Paper Mario: The Thousand-Year Door"},
    {0x0100ED100BA3A000ull, "Mario Kart Live: Home Circuit"},
    {0x0100F15003E64000ull, "Fire Emblem Warriors"},
    {0x0100F2C0115B6000ull, "The Legend of Zelda: Tears of the Kingdom"},
    {0x0100F3400332C000ull, "Xenoblade Chronicles 2"},
    {0x0100F43008C44000ull, "Pokémon Legends: Z-A"},
    {0x0100F4300BF2C000ull, "New Pokémon Snap"},
    {0x0100F4C009322000ull, "Pikmin 3 Deluxe"},
    {0x0100F8F0000A2000ull, "Splatoon 2"},
    {0x0100F8F00C4F2000ull, "DC Super Hero Girls: Teen Power"},
    {0x0100FA5010788000ull, "Game Builder Garage"},
    {0x0100FD8022DAA000ull, "Super Mario Galaxy 2"},
    {0x0100FF500E34A000ull, "Xenoblade Chronicles Definitive Edition"},
    // Popular games from other publishers
    {0x01000CA004DCA000ull, "Human: Fall Flat"},
    {0x010013C00E930000ull, "Hollow Knight: Silksong"},
    {0x0400172028810000ull, "Call of Duty"},
};

typedef struct CachedTitle {
    struct CachedTitle* next;
    uint64_t applicationId;
    char name[];
} CachedTitle;

static CachedTitle* g_cache;
static unsigned g_cacheCount;

const char* titleName(uint64_t applicationId) {
    for (const CachedTitle* item = g_cache; item != NULL; item = item->next) {
        if (item->applicationId == applicationId) {
            return item->name;
        }
    }
    // Static: the plugin's main thread has an 8 KiB stack.
    static char name[PLAT_TITLE_NAME_MAX];
    if (platTitleName(applicationId, name, sizeof(name)) == PLAT_OK &&
        name[0] != '\0') {
        const size_t bytes = strlen(name) + 1;
        CachedTitle* item = g_cacheCount < CACHE_LIMIT
                                ? malloc(sizeof(*item) + bytes)
                                : NULL;
        if (item != NULL) {
            item->applicationId = applicationId;
            memcpy(item->name, name, bytes);
            item->next = g_cache;
            g_cache = item;
            g_cacheCount++;
        }
        return name;
    }
    // Not cached: the console can name the game once it is installed again.
    for (size_t i = 0; i < sizeof(g_known) / sizeof(g_known[0]); i++) {
        if (g_known[i].applicationId == applicationId) {
            return g_known[i].name;
        }
    }
    return NULL;
}

void titlesRelease(void) {
    platTitlesClose();
}
