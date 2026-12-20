// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Curated tables for the sandbox menu. Weapon keys, vehicle model names and the landmark
// coordinates come from letilav0/VISE (plugins/vise-menu, MIT License), which verified them on
// the supported game build. Vehicle and landmark entries are re-checked in the game at use time.

#include <cstddef>
#include <cstdint>

namespace vc {

struct WeaponEntry {
    const char* name;
    uint32_t key;
    uint32_t ammo;
};

inline constexpr WeaponEntry kWeaponCatalog[] = {
    { "Duke 1922", 0x63701876u, 120u },
    { "Fairview Kalinga .50", 0x29EB8AE0u, 120u },
    { "Girardi ES18", 0xB46F4EFEu, 150u },
    { "Girardi ES9", 0x362C337Eu, 120u },
    { "Klose K17", 0x5875B5DCu, 120u },
    { "Klose K17 MCD", 0x58A6DAA2u, 150u },
    { "Schlamm DRX", 0x9FCAD864u, 120u },
    { "Scorpio Nipper .38", 0xA0F6D6A7u, 120u },
    { "Duke Mustang .357", 0x63900E61u, 90u },
    { "Hawk & Little .38", 0xB0942FB7u, 90u },
    { "Hawk & Little Morgan", 0x796A1F2Au, 90u },
    { "Scorpio Akulus", 0xA96D4140u, 90u },
    { "Wortham WCR1", 0x40C2BFB8u, 90u },
    { "AdB PD-90", 0x78F78BADu, 250u },
    { "BZI Vatra", 0x5EA6E528u, 250u },
    { "Deever Tech DSG", 0x3B209582u, 250u },
    { "Schlamm DW-9", 0x42A2194Au, 250u },
    { "Vom Feuer VF5", 0x9B877501u, 250u },
    { "Vom Feuer VF5C", 0xEDDA1BF8u, 250u },
    { "Wortham W-10", 0x241C85A2u, 250u },
    { "Zhang Wu Type 9", 0x817F229Bu, 250u },
    { "Fortune & Son Gorse 425", 0x73C0E6BDu, 80u },
    { "Fortune & Son Moreland 850", 0xF238661Cu, 80u },
    { "Girardi AZ1200", 0x2E40179Cu, 80u },
    { "Girardi Super400", 0xA4C51AAEu, 80u },
    { "Girardi Verro", 0x218CBD7Du, 80u },
    { "Goodwin Comshot 12", 0x8A47693Cu, 80u },
    { "Kozlov KVGA-12", 0x62315124u, 80u },
    { "Mason & Keen Longshot", 0x6EE185ACu, 80u },
    { "Mason & Keen Shortstraw", 0xDD26FA33u, 80u },
    { "Shrewsbury Drifter", 0x3A7F4DE1u, 80u },
    { "Shrewsbury Hobo", 0xF6A49C8Cu, 80u },
    { "AdB FRA", 0xD20C3144u, 240u },
    { "Duke 556", 0x298D4E30u, 240u },
    { "Hillinger Heathen", 0x1CDD313Eu, 240u },
    { "Kozlov Hind", 0x01B42DD9u, 240u },
    { "Kozlov KZ-59", 0x5DD5E66Du, 240u },
    { "Vom Feuer VF-G1", 0xB371B958u, 240u },
    { "Hawk & Little Mediator", 0xE685E32Fu, 180u },
    { "Hillinger M306", 0xACBF3E81u, 180u },
    { "Hillinger M306 TMR", 0xCF339C0Du, 180u },
    { "Wortham W-14", 0x77080F3Eu, 180u },
    { "Wortham W-22", 0x5694B416u, 180u },
    { "Fairview FF-50", 0xF6F083A9u, 60u },
    { "Fairview FF-SR", 0x2F824957u, 60u },
    { "Fortune & Son Laird 350", 0x13A8DC79u, 60u },
    { "Shrewsbury SM-69", 0x3DB03763u, 60u },
    { "Shrewsbury SMS-01", 0xC4E9D4EDu, 60u },
    { "AdB M350 Combat MG", 0xD1882243u, 300u },
    { "Goodwin LMG 6", 0xF2FB85F4u, 300u },
    { "Arras Bullhead", 0x9C7767FEu, 20u },
    { "Deever Tech GLR40", 0x7115D13Au, 20u },
    { "Hauners H-AT RPG", 0x1FEF3CBDu, 20u },
    { "Hillinger Boomer", 0x9A605B86u, 20u },
    { "Arras Flasher", 0xCECD88ABu, 25u },
    { "Coil Shocker", 0xF591E1D5u, 25u },
    { "Flash Grenade", 0x82ACE2D4u, 10u },
    { "Frag Grenade", 0xC24E18BFu, 10u },
    { "Molotov", 0x517AB3F0u, 10u },
    { "Sticky Bomb", 0x25EAE03Cu, 10u },
    { "Aluminum Bat", 0xA856495Au, 1u },
    { "Baseball Bat", 0x29E48687u, 1u },
    { "Baton", 0x304358EDu, 1u },
    { "Brass Knuckles", 0xE9578D10u, 1u },
    { "Bushcraft Knife", 0x8D6185FCu, 1u },
    { "Chef's Knife", 0x98E79C22u, 1u },
    { "Claw Hammer", 0xF59F9D17u, 1u },
    { "Cleaver", 0xD5B28DE0u, 1u },
    { "Club Hammer", 0x92B24A47u, 1u },
    { "Combat Knife", 0x4969611Cu, 1u },
    { "Crowbar", 0xD39BACD9u, 1u },
    { "Diving Knife", 0xEC26DA4Au, 1u },
    { "EDC Knife", 0xBB98E9A9u, 1u },
    { "Fillet Knife", 0x1F1A340Cu, 1u },
    { "Hunting Knife", 0x6B992EEEu, 1u },
    { "Machete", 0xED6E6008u, 1u },
    { "Mallet", 0x72E7B75Cu, 1u },
    { "Pipe", 0x2EDAFB4Bu, 1u },
    { "Pipe Wrench", 0xDC972F17u, 1u },
    { "Pool Cue", 0x25DCBACCu, 1u },
    { "Shovel", 0xFB1F3128u, 1u },
    { "Sledgehammer", 0x027DF103u, 1u },
    { "Spade", 0x44B3E022u, 1u },
    { "Survival Knife", 0xA17B7528u, 1u },
    { "Switchblade", 0x3DEF9F33u, 1u },
    { "Torque Wrench", 0xC64CC482u, 1u },
    { "Vegetable Knife", 0x8A545EC9u, 1u },
    { "Wrench", 0x6531E559u, 1u },
};

struct CatalogVehicle {
    const char* model;
    const char* display;
};

inline constexpr CatalogVehicle kVehiclesSuper[] = {
    { "emerus", "Progen Emerus" },
    { "furia", "Piccia Furia" },
    { "italirsx", "Grotti Itali RSX" },
    { "ragno", "Taci Ragno" },
    { "tempesta", "Pegassi Tempesta" },
    { "thrax", "Truffade Thrax" },
    { "vitello", "Pegassi Vitello" },
    { "zorrusso", "Granforma Zorrusso" },
};
inline constexpr CatalogVehicle kVehiclesSports[] = {
    { "akane", "Declasse Akane" },
    { "animus", "Obey Animus" },
    { "banshee", "Bravado Banshee" },
    { "carbonizzare", "Grotti Carbonizzare" },
    { "chavosxs", "Dinka Chavos XS" },
    { "comet7", "Pfister Comet S2" },
    { "coquette", "Invetero Coquette" },
    { "coquette4", "Invetero Coquette D10" },
    { "cypher", "Ubermacht Cypher" },
    { "drafter", "Obey 8F Drafter" },
    { "elegy", "'90 Annis Elegy" },
    { "fr36", "Fathom FR36" },
    { "futo", "'85 Karin Futo" },
    { "grouse", "'92 Willard Grouse" },
    { "growler", "Pfister Growler" },
    { "jugular", "Ocelot Jugular" },
    { "neon", "Pfister Neon" },
    { "paragon", "Ascot Paragon" },
    { "penumbra", "Maibatsu Penumbra" },
    { "penumbraff", "'97 Maibatsu Penumbra FF" },
    { "raiden", "Coil Raiden" },
    { "schafter3", "Benefactor Schafter V12" },
    { "schafters", "Benefactor Schafter S" },
    { "spritz", "Benefactor Spritz" },
    { "sugoi", "Dinka Sugoi" },
    { "sultan", "Emperor Sultan" },
    { "tailgater2", "Obey Tailgater S" },
    { "vectre", "Emperor Vectre" },
    { "vstr", "Albany V-STR" },
    { "wymankitcar", "Reynolds Kit Car" },
};
inline constexpr CatalogVehicle kVehiclesMuscle[] = {
    { "bogan", "Bravado Bogan" },
    { "buccaneer", "'65 Albany Buccaneer" },
    { "buffalo", "'07 Bravado Buffalo" },
    { "buffalo6", "'19 Bravado Buffalo" },
    { "chino", "'65 Dundreary Chino" },
    { "devanity", "'59 Albany Devanity" },
    { "deviant", "'72 Schyster Deviant" },
    { "dominator", "Vapid Dominator" },
    { "dominator7", "Vapid Dominator ASP" },
    { "dominator9", "Vapid Dominator GT" },
    { "dominatorclassic", "'65 Vapid Dominator" },
    { "gauntlet4", "Bravado Gauntlet Hellfire" },
    { "gauntlet5", "'69 Bravado Gauntlet Custom" },
    { "hermes", "'50 Albany Hermes" },
    { "hustler", "'32 Vapid Hustler" },
    { "impaler5", "'95 Declasse Impaler SZ" },
    { "impaler6", "'80 Declasse Impaler" },
    { "manana", "'77 Albany Manana" },
    { "phoenix", "'77 Imponte Phoenix" },
    { "picador", "'72 Declasse Picador" },
    { "ruiner", "'82 Imponte Ruiner" },
    { "slamvan", "'56 Vapid Slamvan" },
    { "stallion", "'68 Classique Stallion" },
    { "stanier55", "'55 Vapid Stanier" },
    { "tulip", "'72 Declasse Tulip" },
    { "tulip2", "'78 Declasse Tulip M-100" },
    { "vamos", "'74 Declasse Vamos" },
    { "vigero3", "Declasse Vigero ZX Convertible" },
};
inline constexpr CatalogVehicle kVehiclesBikes[] = {
    { "alvinov1", "Principe Alvino V1" },
    { "avarus", "LCC Avarus" },
    { "blade500", "Blade 500" },
    { "carbonrs", "Nagasaki Carbon RS" },
    { "cliffhanger", "'72 Western Cliffhanger" },
    { "double", "Dinka Double-T" },
    { "enduro", "'72 Dinka Enduro" },
    { "esskey", "Principe Esskey" },
    { "fcr", "Ubermacht FCR 1000" },
    { "lectro", "Principe Lectro" },
    { "manchez", "Maibatsu Manchez" },
    { "nightblade2", "Western Nightblade" },
    { "nimbe", "Nagasaki Nimbe" },
    { "pulsebike", "Pulsebike" },
    { "sanchez", "Maibatsu Sanchez" },
    { "sfb1000", "Nagasaki SFB 1000" },
    { "sovereign107", "Western Sovereign 107" },
    { "zombieb", "Western Zombie Bobber" },
};
inline constexpr CatalogVehicle kVehiclesHelicopters[] = {
    { "annihilator", "Annihilator" },
    { "buzzard", "Bottcher Buzzard" },
    { "cargobob", "Hauners Cargobob" },
    { "maverick", "Buckingham Maverick" },
    { "seasparrow", "Nagasaki Sea Sparrow" },
    { "supervolito", "SuperVolito" },
    { "swift", "Buckingham Swift" },
    { "volatus", "Buckingham Volatus" },
};
inline constexpr CatalogVehicle kVehiclesBoats[] = {
    { "airgator", "Airgator Airboat 09" },
    { "azure", "Seashark Azure" },
    { "bombora", "Bombora S23 CCS" },
    { "calder", "Calder CB69" },
    { "crake", "Decker Crake" },
    { "cretacean", "Rugger Cretacean" },
    { "dibnah", "Calder Dibnah" },
    { "dinghy", "Dingus Como" },
    { "flatdeck", "Hulls Flatdeck" },
    { "fortune", "Rugger Fortune" },
    { "hemming", "Rugger Hemming" },
    { "inflatableflamingo", "Inflatable Flamingo" },
    { "inflatabletowring", "Inflatable Towring" },
    { "jetmax", "Jetmax" },
    { "kayak", "Crest Kayak" },
    { "lurepredator", "L35P" },
    { "marquis", "Calder Marquis" },
    { "nepa", "Dingus Nepa" },
    { "pontoon", "Hulls Pontoon" },
    { "rhode", "Rugger Rhode" },
    { "seacab", "Hulls Seacab" },
    { "seaenchantress", "Sea Enchantress" },
    { "seashark", "Hydroblast" },
    { "sedna", "Seashark Sedna" },
    { "shasa", "Calder Shasa" },
    { "skivvy", "Lure Predator L20S" },
    { "speeder700gt", "Speeder 700 GT" },
    { "squalo", "Shitzu Squalo" },
    { "torlan", "Calder Torlan" },
    { "voyager", "Voyager" },
    { "yakuruna", "Calder Yakuruna" },
};

struct VehicleCategory {
    const char* name;
    const CatalogVehicle* items;
    size_t count;
};

inline constexpr VehicleCategory kVehicleCategories[] = {
    { "Super", kVehiclesSuper, sizeof(kVehiclesSuper) / sizeof(kVehiclesSuper[0]) },
    { "Sports", kVehiclesSports, sizeof(kVehiclesSports) / sizeof(kVehiclesSports[0]) },
    { "Muscle", kVehiclesMuscle, sizeof(kVehiclesMuscle) / sizeof(kVehiclesMuscle[0]) },
    { "Bikes", kVehiclesBikes, sizeof(kVehiclesBikes) / sizeof(kVehiclesBikes[0]) },
    { "Helicopters", kVehiclesHelicopters, sizeof(kVehiclesHelicopters) / sizeof(kVehiclesHelicopters[0]) },
    { "Boats", kVehiclesBoats, sizeof(kVehiclesBoats) / sizeof(kVehiclesBoats[0]) },
};

struct Landmark {
    const char* name;
    float x, y, z;
    float headingDeg;
    bool snapGround;  // probe the ground below before placing the player
};

inline constexpr Landmark kLandmarks[] = {
    { "Downtown Core", -1102.213f, 789.837f, 5.5f, 0.0f, true },
    { "Downtown High Tower", -16.9f, -905.0f, 185.0f, 0.0f, true },
    { "Eastern Metro", -488.0f, 1252.0f, 6.5f, 0.0f, true },
    { "Urban Overpass", -1335.05f, 628.4f, 28.0f, 0.0f, true },
    { "Beach Pier", 123.02f, -1631.72f, 15.0f, 0.0f, true },
    { "Harbor Docks", -2275.58f, -5708.98f, 4.33f, 0.0f, true },
    { "Southern Beach", -3066.57f, -3686.25f, 2.28f, 0.0f, true },
    { "Wetlands Edge", -4495.0f, -3739.0f, 6.5f, 0.0f, true },
    { "Inland Corridor", -3028.18f, 3960.15f, 30.0f, 0.0f, true },
    { "Northwest Highlands", -5366.2f, 3482.3f, 68.0f, 0.0f, true },
    { "Port Facility", -6373.7f, 3844.0f, 17.5f, 0.0f, true },
    { "Mountain Peak", -2868.0f, 6081.0f, 156.0f, 0.0f, true },
    { "Sky Overlook (350 m)", -1102.213f, 789.837f, 350.0f, 0.0f, false },
};

} // namespace vc
