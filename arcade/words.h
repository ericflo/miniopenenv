/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* words.h — the dictionary arcade/wordle.c judges against. Not protocol; see
 * docs/TOUR.md.
 *
 * THE ONE FILE UNDER arcade/ THAT ANOTHER ARCADE FILE MAY INCLUDE, and the
 * game itself is the reason: a Wordle player knows the word list. The words
 * are public and the answer is the secret, so the server and the trainer read
 * the same table — arcade/wordle.c to judge a guess, arcade/train.c to narrow
 * the candidates — and neither has learned one thing about the other's
 * internals by doing it. A trainer that included the environment's state
 * struct would be cheating; a trainer that owns a dictionary is a player.
 *
 * WHERE THE WORDS CAME FROM. They were typed into this file from ordinary
 * English vocabulary. Nothing here was downloaded, scraped, or lifted from
 * another program's list, which is why the table ships under this
 * repository's own licence and why building the arcade needs no network. It
 * needs no filesystem either: the dictionary is compiled into the binary, so
 * a lookup is a binary search across contiguous memory rather than a file to
 * find, open, and hope is installed.
 *
 * THE SHAPE IS A CONTRACT, and tools/check.sh rule 19e reads every clause of it
 * back out of this table: lowercase [a-z] only, exactly five letters, strictly
 * ascending ASCII order — which is uniqueness and order in one comparison — and
 * at least eight hundred entries. Three readers depend on those clauses: the
 * binary search needs the order, the seeded answer pick needs a word's index to
 * be stable, and wordle.c's `feedback` needs every byte it copies into an
 * observation to have come from this table instead of off a socket. (That rule
 * was promised by this paragraph before it existed, and the promise held for
 * exactly as long as nobody edited the list.)
 *
 * THE ORDER IS LOAD-BEARING ONCE MORE, in a way worth knowing before you edit:
 * `reset {"seed": N}` answers with ARCADE_WORDS[mix(N) % ARCADE_WORDS_N], so
 * inserting one word at the top shifts the answer that every seed selects.
 * That is not a defect, it is what reproducibility costs — but the transcripts
 * in arcade/recordings.txt pin particular seeds to particular answers, and
 * editing this list is how those recordings go stale.
 *
 * The count is DERIVED and never typed: ARCADE_WORDS_N is a sizeof over the
 * table, so a word added by hand cannot disagree with a number typed by hand.
 * Rows are fixed-width `char[6]`, which makes ARCADE_WORDS[i] an ordinary
 * NUL-terminated C string and the whole dictionary one flat block of memory. */

#ifndef ARCADE_WORDS_H
#define ARCADE_WORDS_H

/* Five letters and the NUL. The array is `static` because a header that
 * defines an object is honest about it: each translation unit that includes
 * this file gets its own copy of a few kilobytes, and neither of the two that
 * do is a library. */
/* clang-format off */
static const char ARCADE_WORDS[][6] = {
    "abide", "about", "above", "abuse", "actor", "acute", "adapt", "admit",
    "adobe", "adopt", "adore", "adult", "after", "again", "agent", "agile",
    "aging", "agree", "ahead", "aisle", "alarm", "album", "alert", "algae",
    "alibi", "alien", "align", "alike", "alive", "allow", "alloy", "alone",
    "along", "aloud", "alpha", "altar", "alter", "amber", "amend", "among",
    "ample", "amuse", "angel", "anger", "angle", "angry", "ankle", "annex",
    "annoy", "apart", "apple", "apply", "apron", "arena", "argue", "arise",
    "armor", "aroma", "arose", "array", "arrow", "arson", "aside", "asked",
    "asset", "audio", "audit", "avert", "avoid", "await", "awake", "award",
    "aware", "awful", "awoke", "axiom", "bacon", "badge", "bagel", "baker",
    "balmy", "banjo", "barge", "basic", "basil", "basin", "basis", "batch",
    "bathe", "baton", "beach", "beard", "beast", "began", "begin", "begun",
    "being", "belly", "below", "bench", "berry", "beset", "binge", "birch",
    "birth", "bison", "black", "blade", "blame", "bland", "blank", "blast",
    "blaze", "bleak", "bleed", "blend", "bless", "blind", "blink", "bliss",
    "block", "blond", "blood", "bloom", "blown", "blues", "bluff", "blunt",
    "blurb", "blush", "board", "boast", "bogus", "bonus", "boost", "booth",
    "bored", "borne", "bound", "boxer", "brace", "braid", "brain", "brake",
    "brand", "brash", "brass", "brave", "bread", "break", "breed", "brick",
    "bride", "brief", "bring", "brink", "brisk", "broad", "broil", "brood",
    "brook", "broom", "broth", "brown", "brush", "buddy", "budge", "buggy",
    "build", "built", "bulge", "bulky", "bunch", "bunny", "burly", "burnt",
    "burst", "bushy", "buyer", "cabin", "cable", "cache", "cadet", "cameo",
    "canal", "candy", "canoe", "cargo", "carol", "carry", "carve", "catch",
    "cater", "cause", "cease", "cedar", "chain", "chair", "chalk", "champ",
    "chant", "chaos", "charm", "chart", "chase", "chasm", "cheap", "cheat",
    "check", "cheek", "cheer", "chess", "chest", "chief", "child", "chili",
    "chill", "chime", "choir", "choke", "chord", "chore", "chose", "chunk",
    "churn", "cider", "cigar", "civic", "civil", "claim", "clamp", "clash",
    "clasp", "class", "clean", "clear", "clerk", "click", "cliff", "climb",
    "cling", "clink", "cloak", "clock", "clone", "close", "cloth", "cloud",
    "clown", "clump", "clung", "coach", "coast", "cobra", "cocoa", "colon",
    "color", "comet", "comic", "comma", "coral", "couch", "cough", "could",
    "count", "court", "cover", "covet", "crack", "craft", "crane", "crank",
    "crash", "crate", "crave", "crawl", "craze", "crazy", "cream", "creed",
    "creek", "creep", "crest", "crime", "crisp", "crook", "cross", "crowd",
    "crown", "crude", "cruel", "crumb", "crush", "crust", "cubic", "curly",
    "curry", "curse", "curve", "cycle", "daily", "dairy", "daisy", "dance",
    "dealt", "death", "debit", "debut", "decay", "decor", "decoy", "defer",
    "deity", "delay", "delta", "demon", "dense", "depot", "depth", "derby",
    "deter", "detox", "devil", "diary", "diner", "dingy", "dirty", "disco",
    "ditch", "diver", "dizzy", "dodge", "doing", "donor", "donut", "doubt",
    "dough", "dozen", "draft", "drain", "drama", "drank", "drape", "drawn",
    "dread", "dream", "dress", "dried", "drift", "drill", "drink", "drive",
    "drone", "drool", "droop", "drove", "drown", "dryer", "dwarf", "dwell",
    "dying", "eager", "eagle", "early", "earth", "easel", "eaten", "eater",
    "ebony", "eerie", "eight", "elbow", "elder", "elect", "elite", "elope",
    "email", "ember", "empty", "enact", "ended", "enemy", "enjoy", "enter",
    "entry", "epoch", "equal", "equip", "erase", "erect", "error", "erupt",
    "essay", "ether", "ethic", "evade", "event", "every", "evict", "evoke",
    "exact", "excel", "exert", "exile", "exist", "expel", "extra", "fable",
    "faced", "facet", "faded", "fairy", "faith", "false", "fancy", "fatal",
    "fault", "favor", "feast", "fence", "ferry", "fetch", "fever", "fiber",
    "fiery", "fifth", "fifty", "fight", "filed", "filth", "final", "finch",
    "finer", "first", "fishy", "fixed", "fizzy", "flair", "flake", "flame",
    "flank", "flare", "flash", "flask", "fleet", "flesh", "flick", "fling",
    "flint", "flirt", "float", "flock", "flood", "floor", "floss", "flour",
    "flown", "fluff", "fluid", "flung", "flush", "flute", "foamy", "focal",
    "focus", "foggy", "folly", "forge", "forth", "forty", "forum", "found",
    "frail", "frame", "frank", "fraud", "freak", "fresh", "fried", "frill",
    "frost", "froth", "frown", "froze", "fruit", "fudge", "fully", "fungi",
    "funky", "funny", "furry", "fussy", "fuzzy", "gamer", "gamma", "gauge",
    "gecko", "geese", "genie", "genre", "ghost", "ghoul", "giant", "giddy",
    "given", "giver", "glade", "gland", "glare", "glass", "glaze", "gleam",
    "glide", "glint", "globe", "gloom", "glory", "gloss", "glove", "glued",
    "gnome", "going", "goofy", "goose", "gorge", "grace", "grade", "graft",
    "grain", "grand", "grant", "grape", "graph", "grasp", "grass", "grate",
    "grave", "gravy", "graze", "great", "greed", "green", "greet", "grief",
    "grill", "grime", "grimy", "grind", "gripe", "groan", "groom", "gross",
    "group", "grove", "growl", "grown", "gruff", "grunt", "guard", "guess",
    "guest", "guide", "guild", "guilt", "guise", "gully", "gummy", "gusty",
    "habit", "hairy", "halve", "handy", "happy", "hardy", "harsh", "haste",
    "hasty", "hatch", "haunt", "haven", "havoc", "hazel", "heady", "heard",
    "heart", "heave", "heavy", "hedge", "hefty", "heist", "hello", "hence",
    "heron", "hilly", "hinge", "hippo", "hitch", "hoard", "hobby", "hoist",
    "holly", "honey", "honor", "horde", "horse", "hotel", "hound", "house",
    "hover", "human", "humid", "humor", "hunch", "hurry", "husky", "hyena",
    "hyper", "icing", "ideal", "idiom", "igloo", "image", "imply", "inbox",
    "incur", "index", "infer", "inlet", "inner", "input", "inter", "irate",
    "irony", "issue", "itchy", "ivory", "jaunt", "jeans", "jelly", "jerky",
    "jewel", "joint", "joker", "jolly", "joust", "judge", "juice", "juicy",
    "jumbo", "jumpy", "karma", "kayak", "kebab", "kiosk", "kitty", "knack",
    "knead", "kneel", "knelt", "knife", "knock", "known", "koala", "label",
    "labor", "lapse", "large", "laser", "latch", "later", "latte", "laugh",
    "layer", "leafy", "leaky", "learn", "lease", "leash", "least", "leave",
    "ledge", "leech", "legal", "lemon", "level", "lever", "light", "liken",
    "lilac", "limbo", "limit", "linen", "liner", "llama", "lobby", "local",
    "lodge", "lofty", "logic", "login", "loose", "loser", "lotus", "louse",
    "lousy", "loved", "lower", "loyal", "lucid", "lucky", "lumpy", "lunar",
    "lunch", "lunge", "lurch", "lusty", "lying", "lyric", "macro", "madam",
    "magic", "maize", "major", "maker", "mango", "mania", "manor", "maple",
    "march", "marry", "marsh", "match", "maybe", "mayor", "meant", "meaty",
    "medal", "media", "medic", "melon", "mercy", "merge", "merit", "merry",
    "messy", "metal", "meter", "metro", "micro", "midst", "might", "milky",
    "mimic", "mince", "miner", "minor", "mixed", "mixer", "model", "modem",
    "moist", "moldy", "money", "month", "moody", "moose", "moral", "morph",
    "motel", "motif", "motor", "motto", "mound", "mount", "mourn", "mouse",
    "mouth", "mover", "movie", "mower", "muddy", "mulch", "mummy", "munch",
    "murky", "mushy", "music", "musty", "nacho", "naive", "naked", "named",
    "nasty", "naval", "needy", "neigh", "nerdy", "nerve", "never", "newer",
    "newly", "nicer", "niche", "niece", "night", "ninja", "ninth", "noble",
    "noise", "noisy", "nomad", "north", "notch", "noted", "novel", "nudge",
    "nurse", "nutty", "nylon", "nymph", "oasis", "occur", "ocean", "offer",
    "often", "oiled", "olive", "omega", "onion", "onset", "opera", "optic",
    "orbit", "order", "organ", "other", "otter", "ought", "ounce", "outer",
    "overt", "owing", "owner", "oxide", "ozone", "paint", "panda", "panel",
    "panic", "paper", "parka", "parse", "party", "pasta", "paste", "patch",
    "patio", "payer", "peace", "peach", "pearl", "pedal", "penny", "perch",
    "peril", "perky", "pesky", "petal", "petty", "phase", "phone", "photo",
    "piano", "picky", "piece", "pilot", "pinch", "pious", "pitch", "pivot",
    "pixel", "pizza", "place", "plaid", "plain", "plane", "plank", "plant",
    "plate", "plaza", "plead", "pleat", "pluck", "plumb", "plume", "plump",
    "plush", "poach", "point", "poker", "polar", "porch", "pouch", "pound",
    "power", "prank", "prawn", "press", "price", "pride", "prime", "print",
    "prior", "prism", "prize", "probe", "prone", "proof", "proud", "prove",
    "prowl", "proxy", "prune", "psalm", "puffy", "pulse", "punch", "pupil",
    "puppy", "purge", "purse", "pushy", "putty", "quack", "quail", "quake",
    "quark", "quart", "queen", "quell", "query", "quest", "queue", "quick",
    "quiet", "quilt", "quirk", "quite", "quota", "quote", "rabid", "racer",
    "radar", "radio", "rainy", "raise", "rally", "ramen", "ranch", "range",
    "rapid", "ratio", "raven", "razor", "reach", "react", "ready", "realm",
    "rebel", "recap", "refer", "reign", "relax", "relay", "renew", "repay",
    "repel", "reply", "reset", "retro", "reuse", "rhino", "rhyme", "rider",
    "ridge", "rifle", "right", "rigid", "rinse", "ripen", "risen", "risky",
    "rival", "river", "roast", "robin", "robot", "rocky", "rodeo", "rogue",
    "roomy", "rough", "round", "route", "royal", "rugby", "ruler", "rumor",
    "rural", "rusty", "safer", "saint", "salad", "salon", "salsa", "salty",
    "sandy", "sauce", "sauna", "savor", "savvy", "scale", "scalp", "scant",
    "scare", "scarf", "scary", "scene", "scent", "scold", "scoop", "scope",
    "score", "scout", "scrap", "scrub", "scuba", "sedan", "seedy", "seize",
    "sense", "serum", "serve", "setup", "seven", "shack", "shade", "shady",
    "shaft", "shake", "shaky", "shall", "shame", "shape", "shard", "share",
    "shark", "sharp", "shave", "shawl", "shear", "sheep", "sheer", "sheet",
    "shelf", "shell", "shift", "shine", "shiny", "shirt", "shock", "shone",
    "shook", "shoot", "shore", "short", "shout", "shove", "shown", "showy",
    "shrub", "shrug", "sight", "silky", "silly", "since", "siren", "sixth",
    "sixty", "skate", "skier", "skill", "skirt", "skull", "skunk", "slack",
    "slain", "slant", "slash", "slate", "sleek", "sleep", "sleet", "slept",
    "slice", "slick", "slide", "slime", "slimy", "sling", "slope", "sloth",
    "slump", "slung", "slush", "small", "smart", "smash", "smear", "smell",
    "smile", "smirk", "smoke", "smoky", "snack", "snail", "snake", "snare",
    "snarl", "sneak", "sneer", "sniff", "snipe", "snoop", "snore", "snort",
    "snout", "snowy", "snuck", "sober", "soggy", "solar", "solid", "sonic",
    "sorry", "sound", "south", "space", "spade", "spare", "spark", "spawn",
    "speak", "spear", "speck", "speed", "spell", "spend", "spent", "spice",
    "spicy", "spike", "spiky", "spill", "spine", "spire", "spite", "split",
    "spoil", "spoke", "spook", "spool", "spoon", "sport", "spout", "spray",
    "spree", "spurt", "squad", "squat", "squid", "stack", "staff", "stage",
    "stain", "stair", "stake", "stale", "stalk", "stall", "stamp", "stand",
    "stark", "start", "stash", "state", "steak", "steal", "steam", "steed",
    "steel", "steep", "steer", "stern", "stick", "stiff", "still", "sting",
    "stink", "stint", "stock", "stole", "stomp", "stone", "stony", "stood",
    "stool", "stoop", "store", "stork", "storm", "story", "stout", "stove",
    "strap", "straw", "stray", "strip", "strut", "stuck", "study", "stuff",
    "stump", "stung", "stunt", "style", "sugar", "suite", "sunny", "super",
    "surge", "swamp", "swarm", "swear", "sweat", "sweep", "sweet", "swell",
    "swept", "swift", "swine", "swing", "swirl", "swoop", "sword", "sworn",
    "syrup", "table", "taboo", "tacky", "tally", "tango", "taste", "tasty",
    "taunt", "teach", "tease", "teeth", "tempo", "tempt", "tenor", "tense",
    "tenth", "thank", "theft", "their", "theme", "there", "these", "thick",
    "thief", "thigh", "thing", "think", "third", "thorn", "those", "three",
    "threw", "throb", "throw", "thumb", "thump", "tiara", "tidal", "tiger",
    "tight", "timer", "timid", "tipsy", "titan", "title", "toast", "today",
    "token", "tonic", "tooth", "topaz", "topic", "torch", "total", "touch",
    "tough", "towel", "tower", "toxic", "toxin", "trace", "track", "tract",
    "trade", "trail", "train", "trait", "tramp", "trash", "tread", "treat",
    "trend", "trial", "tribe", "trick", "tried", "tries", "troll", "troop",
    "trout", "truce", "truck", "truly", "trump", "trunk", "trust", "truth",
    "tulip", "tumor", "turbo", "tutor", "tweak", "tweed", "tweet", "twice",
    "twine", "twirl", "twist", "tying", "ulcer", "ultra", "uncle", "under",
    "unify", "union", "unite", "unity", "until", "upper", "upset", "urban",
    "urged", "usage", "usher", "usual", "utter", "vague", "valid", "valor",
    "value", "valve", "vapor", "vault", "vegan", "venom", "venue", "verge",
    "verse", "video", "villa", "vinyl", "viper", "viral", "virus", "visit",
    "vista", "vital", "vivid", "vocal", "vodka", "vogue", "voice", "voter",
    "vowel", "wager", "wagon", "waist", "waltz", "waste", "watch", "water",
    "weary", "weave", "wedge", "weigh", "weird", "whack", "whale", "wheat",
    "wheel", "where", "which", "whiff", "while", "whine", "whirl", "whisk",
    "white", "whole", "whose", "widen", "wider", "widow", "width", "wield",
    "windy", "wired", "wiser", "witch", "witty", "woman", "women", "woody",
    "world", "worry", "worse", "worst", "worth", "would", "wound", "woven",
    "wrath", "wreck", "wrist", "write", "wrong", "wrote", "wrung", "xenon",
    "yacht", "yearn", "yeast", "yield", "young", "yours", "youth", "yummy",
    "zebra", "zippy",
};
/* clang-format on */

/* The only number in this file, and it is a sizeof rather than a claim. */
#define ARCADE_WORDS_N ((int) (sizeof ARCADE_WORDS / sizeof ARCADE_WORDS[0]))

#endif /* ARCADE_WORDS_H */
