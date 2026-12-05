/*
 * Hardcore and Self-Found challenge modes.
 *
 * A character opts in at level 1 from a registrar in its starting zone, and only
 * if it was created while the feature was enabled and has never been given
 * anything (trade, player mail, auction house, master loot) - see Taint().
 *
 * Hardcore (HC)
 *   - death is permanent: the character stays a ghost, every resurrection path is
 *     refused (battleground deaths do not count)
 *   - below max level: open-world groups only with other real hardcore players;
 *     inside a dungeon (or near its entrance) also with bots, which "die for real"
 *     there: a bot that dies in a group with a hardcore player below max level is
 *     removed from the group and may not rejoin it
 *   - protected from the other faction unless flagged by /pvp or by attacking a
 *     PvP-flagged enemy NPC; cannot attack the other faction while unflagged
 *   - no hearthstone / Astral Recall while invulnerable, except Light of Elune
 * Self-Found (SSF)
 *   - no trade, auction house or player mail (bots count as players)
 *   - below max level: one open-world group window of N minutes, then a cooldown;
 *     dungeon groups (inside or near the entrance) are unrestricted
 *   - can be dropped at the Watcher in Ironforge / Undercity, never re-enabled
 * Both (below max level): one dungeon per lockout period, a group battleground
 * queue is refused. Hardcore grouping rules take precedence over Self-Found ones.
 *
 * State lives in characters.character_hardcore, cached here for every row. Hot
 * per-player flags (mode, dead, gift watch) are mirrored on Player so combat
 * checks need no lock. Group changes are only made from Update() (world thread).
 */

#ifndef HARDCORE_MGR_H
#define HARDCORE_MGR_H

#include "Common.h"
#include "Policies/Singleton.h"
#include "Entities/ObjectGuid.h"

#include <ctime>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

class Player;
class Group;
class Map;
class Unit;
class Creature;
class WorldObject;
struct Mail;

enum HardcoreMode : uint8
{
    HARDCORE_MODE_NONE      = 0x00,
    HARDCORE_MODE_HARDCORE  = 0x01,
    HARDCORE_MODE_SELFFOUND = 0x02,
};

struct HardcoreData
{
    uint32 guid = 0;
    bool eligible = true;               // created with the feature on, never given anything
    uint8 mode = HARDCORE_MODE_NONE;
    bool ssfDropped = false;
    time_t signupTime = 0;
    bool dead = false;
    time_t deathTime = 0;
    uint32 deathLevel = 0;
    uint32 deathMap = 0;
    uint32 deathZone = 0;
    std::string killer;
    time_t maxLevelTime = 0;
    time_t dungeonLockUntil = 0;
    uint32 dungeonLockMap = 0;
    uint32 dungeonLockInstance = 0;
    time_t groupWindowStart = 0;        // Self-Found open-world group window
    // transient
    uint8 windowWarned = 0;             // 1 = 5 min warning sent, 2 = 1 min warning sent
};

struct HardcoreEntrance
{
    uint32 mapId;
    float x, y, z;
    uint32 targetMap;
};

class HardcoreMgr
{
    public:
        HardcoreMgr() = default;

        void Initialize();
        void Update(uint32 diff);
        bool IsEnabled() const { return m_enabled; }
        uint32 GetMaxLevel() const { return m_maxLevel; }

        // character lifecycle
        void OnCharacterCreated(uint32 guidLow);
        void OnCharacterDeleted(uint32 guidLow);
        void OnLoad(Player* player);             // as the character is loaded (before anything can resurrect it)
        void OnLogin(Player* player);            // after the player is in the world
        void OnLogout(Player* player);
        void OnLevelChanged(Player* player);

        // sign-up / drop (registrar and watcher NPCs)
        bool CanSignUp(Player* player, std::string& reason);
        bool SignUp(Player* player, uint8 mode, std::string& reason);
        bool DropSelfFound(Player* player);
        bool HasDroppedSelfFound(Player* player);

        // death
        void NoteKiller(Player* victim, Unit* killer);
        void OnPlayerDeath(Player* player);      // map thread
        bool BlocksResurrection(Player* player) const;
        void SendPermanentDeathNotice(Player* player) const;

        // gifts before sign-up
        void Taint(Player* player, char const* how);

        // grouping
        bool CanGroup(Player* inviter, Player* invitee, std::string& reason);
        void OnGroupJoined(Player* player);      // start a Self-Found window if needed
        bool CanQueueBattlegroundAsGroup(Player* player, std::string& reason);
        bool IsBotBarredFromGroup(Player* bot, Group* group) const;

        // dungeons
        bool CanEnterDungeon(Player* player, uint32 mapId, uint32 instanceId, std::string& reason);
        void OnEnterDungeon(Player* player, Map* map);

        // self-found
        bool IsSelfFoundGuid(uint32 guidLow);
        bool BlocksTrade(Player* player, Player* other, std::string& reason) const;
        void ReturnPlayerMail(Player* player);

        // hearthstone while invulnerable
        bool BlocksRecall(Player* player, uint32 spellId) const;

        // GM / status
        std::string DescribeStatus(uint32 guidLow);
        bool GmRevive(uint32 guidLow);
        bool GmReset(uint32 guidLow);
        bool GmSetMode(uint32 guidLow, uint8 mode);
        bool GmSetEligible(uint32 guidLow, bool eligible);

    private:
        bool IsRestricted(Player const* player) const;
        bool InDungeonZone(Player const* player) const;
        bool PartnerAllowed(Player* player, Player* partner, bool dungeonZone, bool windowOpen) const;
        bool WindowActive(HardcoreData const& d, time_t now) const;
        bool WindowAvailable(HardcoreData const& d, time_t now) const;
        void Enforce(Player* player, time_t now);
        void ApplyToPlayer(Player* player, HardcoreData const* d);
        void Save(HardcoreData const& d);
        HardcoreData* Find(uint32 guidLow);      // caller holds m_lock
        std::string FormatDuration(time_t secs) const;
        void LoadEntrances();

        bool m_enabled = false;
        uint32 m_maxLevel = 60;
        float m_entranceRadius = 60.0f;
        uint32 m_windowSecs = 30 * MINUTE;
        uint32 m_windowCooldownSecs = 24 * HOUR;
        uint32 m_dungeonLockSecs = 24 * HOUR;
        uint32 m_sinceCheckMs = 0;

        mutable std::recursive_mutex m_lock;
        std::unordered_map<uint32, HardcoreData> m_data;
        std::unordered_map<uint32, std::string> m_pendingKiller;          // guid -> killer name
        std::set<uint32> m_online;                                         // online players with a mode
        std::vector<std::pair<uint32, uint32>> m_pendingBotRemovals;     // bot guid, group id
        std::set<std::pair<uint32, uint32>> m_barredBots;                // group id, bot guid
        std::vector<HardcoreEntrance> m_entrances;
};

#define sHardcoreMgr MaNGOS::Singleton<HardcoreMgr>::Instance()

#endif
