#include "Hardcore/HardcoreMgr.h"

#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Entities/Player.h"
#include "Globals/ObjectMgr.h"
#include "Groups/Group.h"
#include "Log/Log.h"
#include "Mails/Mail.h"
#include "Maps/Map.h"
#include "Server/DBCStores.h"
#include "Server/WorldSession.h"
#include "Spells/SpellAuras.h"
#include "World/World.h"
#include "Config/Config.h"

INSTANTIATE_SINGLETON_1(HardcoreMgr);

namespace
{
    uint32 const SPELL_HEARTHSTONE     = 8690;
    uint32 const SPELL_ASTRAL_RECALL   = 556;
    uint32 const SPELL_LIGHT_OF_ELUNE  = 6724;
    uint32 const ENFORCE_INTERVAL_MS   = 2000;

    void Tell(Player* player, std::string const& text)
    {
        if (player && player->GetSession())
            ChatHandler(player).SendSysMessage(text.c_str());
    }
}

// ---------------------------------------------------------------------------
// setup and persistence
// ---------------------------------------------------------------------------

void HardcoreMgr::Initialize()
{
    m_enabled            = sConfig.GetBoolDefault("Hardcore.Enable", false);
    m_maxLevel           = std::max(2, sConfig.GetIntDefault("Hardcore.MaxLevel", 60));
    m_entranceRadius     = std::max(0.0f, sConfig.GetFloatDefault("Hardcore.EntranceRadius", 60.0f));
    m_windowSecs         = std::max(1, sConfig.GetIntDefault("Hardcore.SelfFoundGroupWindowMinutes", 30)) * MINUTE;
    m_windowCooldownSecs = std::max(0, sConfig.GetIntDefault("Hardcore.SelfFoundGroupCooldownHours", 24)) * HOUR;
    m_dungeonLockSecs    = std::max(0, sConfig.GetIntDefault("Hardcore.DungeonLockoutHours", 24)) * HOUR;

    std::lock_guard<std::recursive_mutex> guard(m_lock);
    m_data.clear();

    auto result = CharacterDatabase.Query(
        "SELECT guid, eligible, mode, ssf_dropped, signup_time, dead, death_time, death_level, death_map, death_zone, killer, "
        "max_level_time, dungeon_lock_until, dungeon_lock_map, dungeon_lock_instance, group_window_start FROM character_hardcore");
    if (result)
    {
        do
        {
            Field* f = result->Fetch();
            HardcoreData d;
            d.guid                = f[0].GetUInt32();
            d.eligible            = f[1].GetBool();
            d.mode                = f[2].GetUInt8();
            d.ssfDropped          = f[3].GetBool();
            d.signupTime          = time_t(f[4].GetUInt64());
            d.dead                = f[5].GetBool();
            d.deathTime           = time_t(f[6].GetUInt64());
            d.deathLevel          = f[7].GetUInt32();
            d.deathMap            = f[8].GetUInt32();
            d.deathZone           = f[9].GetUInt32();
            d.killer              = f[10].GetCppString();
            d.maxLevelTime        = time_t(f[11].GetUInt64());
            d.dungeonLockUntil    = time_t(f[12].GetUInt64());
            d.dungeonLockMap      = f[13].GetUInt32();
            d.dungeonLockInstance = f[14].GetUInt32();
            d.groupWindowStart    = time_t(f[15].GetUInt64());
            m_data[d.guid] = d;
        }
        while (result->NextRow());
    }

    LoadEntrances();

    sLog.outString(">> Hardcore: %s, %u character rows, %u dungeon entrances", m_enabled ? "enabled" : "disabled",
                   uint32(m_data.size()), uint32(m_entrances.size()));
}

void HardcoreMgr::LoadEntrances()
{
    m_entrances.clear();
    for (uint32 mapId = 0; mapId < sMapStore.GetNumRows(); ++mapId)
    {
        MapEntry const* mapEntry = sMapStore.LookupEntry(mapId);
        if (!mapEntry || !mapEntry->IsDungeon())
            continue;

        for (uint32 triggerId : sObjectMgr.GetMapEntranceTriggers(mapId))
        {
            AreaTriggerEntry const* at = sAreaTriggerStore.LookupEntry(triggerId);
            if (!at || at->mapid == mapId)          // only the way in, not internal triggers
                continue;
            m_entrances.push_back({ at->mapid, at->x, at->y, at->z, mapId });
        }
    }
}

void HardcoreMgr::Save(HardcoreData const& d)
{
    std::string killer = d.killer;
    CharacterDatabase.escape_string(killer);
    CharacterDatabase.PExecute(
        "REPLACE INTO character_hardcore (guid, eligible, mode, ssf_dropped, signup_time, dead, death_time, death_level, death_map, "
        "death_zone, killer, max_level_time, dungeon_lock_until, dungeon_lock_map, dungeon_lock_instance, group_window_start) VALUES "
        "('%u', '%u', '%u', '%u', '" UI64FMTD "', '%u', '" UI64FMTD "', '%u', '%u', '%u', '%s', '" UI64FMTD "', '" UI64FMTD "', '%u', '%u', '" UI64FMTD "')",
        d.guid, uint32(d.eligible), uint32(d.mode), uint32(d.ssfDropped), uint64(d.signupTime), uint32(d.dead), uint64(d.deathTime),
        d.deathLevel, d.deathMap, d.deathZone, killer.c_str(), uint64(d.maxLevelTime), uint64(d.dungeonLockUntil), d.dungeonLockMap,
        d.dungeonLockInstance, uint64(d.groupWindowStart));
}

HardcoreData* HardcoreMgr::Find(uint32 guidLow)
{
    auto itr = m_data.find(guidLow);
    return itr == m_data.end() ? nullptr : &itr->second;
}

std::string HardcoreMgr::FormatDuration(time_t secs) const
{
    if (secs < 0)
        secs = 0;
    uint32 h = uint32(secs / HOUR), m = uint32((secs % HOUR) / MINUTE), s = uint32(secs % MINUTE);
    char buf[64];
    if (h)
        snprintf(buf, sizeof(buf), "%uh %um", h, m);
    else if (m)
        snprintf(buf, sizeof(buf), "%um %us", m, s);
    else
        snprintf(buf, sizeof(buf), "%us", s);
    return buf;
}

void HardcoreMgr::ApplyToPlayer(Player* player, HardcoreData const* d)
{
    if (!m_enabled || !d)
    {
        player->SetHardcoreState(HARDCORE_MODE_NONE, false, false);
        return;
    }
    bool const watch = d->eligible && d->mode == HARDCORE_MODE_NONE && player->GetLevel() <= 1;
    player->SetHardcoreState(d->mode, d->dead, watch);
}

// ---------------------------------------------------------------------------
// character lifecycle
// ---------------------------------------------------------------------------

void HardcoreMgr::OnCharacterCreated(uint32 guidLow)
{
    if (!m_enabled)
        return;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData d;
    d.guid = guidLow;
    m_data[guidLow] = d;
    Save(d);
}

void HardcoreMgr::OnCharacterDeleted(uint32 guidLow)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    m_data.erase(guidLow);
    m_online.erase(guidLow);
    CharacterDatabase.PExecute("DELETE FROM character_hardcore WHERE guid = '%u'", guidLow);
}

void HardcoreMgr::OnLoad(Player* player)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    ApplyToPlayer(player, Find(player->GetGUIDLow()));
}

void HardcoreMgr::OnLogin(Player* player)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    ApplyToPlayer(player, d);
    if (!m_enabled || !d || d->mode == HARDCORE_MODE_NONE)
        return;

    m_online.insert(d->guid);

    if (d->dead && !player->IsAlive() && !player->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST) && !player->GetCorpse())
    {
        // logged in dead without a corpse: become the ghost the death made you
        player->BuildPlayerRepop();
    }
    if (d->dead)
        SendPermanentDeathNotice(player);
}

void HardcoreMgr::OnLogout(Player* player)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    m_online.erase(player->GetGUIDLow());
    m_pendingKiller.erase(player->GetGUIDLow());
}

void HardcoreMgr::OnLevelChanged(Player* player)
{
    if (!m_enabled)
        return;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    if (!d)
        return;

    if (player->GetLevel() > 1 && player->IsHardcoreGiftWatched())
        ApplyToPlayer(player, d);                       // a level 2 character can no longer sign up

    if (d->mode != HARDCORE_MODE_NONE && player->GetLevel() >= m_maxLevel && !d->maxLevelTime)
    {
        d->maxLevelTime = time(nullptr);
        Save(*d);
        Tell(player, "You have reached the highest level without falling. The grouping and dungeon restrictions of your challenge are lifted.");
    }
}

// ---------------------------------------------------------------------------
// sign-up
// ---------------------------------------------------------------------------

bool HardcoreMgr::CanSignUp(Player* player, std::string& reason)
{
    if (!m_enabled)
    {
        reason = "These challenges are not open at this time.";
        return false;
    }
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    if (!d)
    {
        reason = "Only adventurers who began their journey after these challenges were introduced may take them on.";
        return false;
    }
    if (d->mode != HARDCORE_MODE_NONE)
    {
        reason = "You have already chosen your path.";
        return false;
    }
    if (player->GetLevel() > 1)
    {
        reason = "Only those taking their very first steps (level 1) may take on these challenges.";
        return false;
    }
    if (!d->eligible)
    {
        reason = "You have already accepted help from others (a trade, mail, the auction house or a looted gift). Only those who have never been given anything may take on these challenges.";
        return false;
    }
    return true;
}

bool HardcoreMgr::SignUp(Player* player, uint8 mode, std::string& reason)
{
    if (!CanSignUp(player, reason))
        return false;
    {
        std::lock_guard<std::recursive_mutex> guard(m_lock);
        HardcoreData* d = Find(player->GetGUIDLow());
        if (!d)
            return false;
        d->mode = mode;
        d->signupTime = time(nullptr);
        Save(*d);
        ApplyToPlayer(player, d);
        m_online.insert(d->guid);
    }
    ReturnPlayerMail(player);
    sLog.outString("Hardcore: %s (guid %u) signed up for%s%s", player->GetName(), player->GetGUIDLow(),
                   (mode & HARDCORE_MODE_HARDCORE) ? " Hardcore" : "", (mode & HARDCORE_MODE_SELFFOUND) ? " Self-Found" : "");
    return true;
}

bool HardcoreMgr::DropSelfFound(Player* player)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    if (!d || !(d->mode & HARDCORE_MODE_SELFFOUND))
        return false;
    d->mode &= ~HARDCORE_MODE_SELFFOUND;
    d->ssfDropped = true;
    d->groupWindowStart = 0;
    if (!(d->mode & HARDCORE_MODE_HARDCORE))
    {
        d->dungeonLockUntil = 0;
        m_online.erase(d->guid);
    }
    Save(*d);
    ApplyToPlayer(player, d);
    sLog.outString("Hardcore: %s (guid %u) dropped Self-Found", player->GetName(), player->GetGUIDLow());
    return true;
}

bool HardcoreMgr::HasDroppedSelfFound(Player* player)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    return d && d->ssfDropped;
}

void HardcoreMgr::Taint(Player* player, char const* how)
{
    if (!player || !player->IsHardcoreGiftWatched())
        return;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    if (!d || !d->eligible)
        return;
    d->eligible = false;
    Save(*d);
    ApplyToPlayer(player, d);
    sLog.outString("Hardcore: %s (guid %u) is no longer eligible to sign up (%s)", player->GetName(), player->GetGUIDLow(), how);
}

void HardcoreMgr::ReturnPlayerMail(Player* player)
{
    // mail from other players carrying items, gold or a COD goes back to its sender
    std::vector<Mail*> toReturn;
    for (PlayerMails::iterator itr = player->GetMailBegin(); itr != player->GetMailEnd(); ++itr)
    {
        Mail* m = *itr;
        if (m->state == MAIL_STATE_DELETED || m->messageType != MAIL_NORMAL || !m->sender || m->stationery == MAIL_STATIONERY_GM)
            continue;
        if (!m->HasItems() && !m->money && !m->COD)
            continue;
        toReturn.push_back(m);
    }

    for (Mail* m : toReturn)
    {
        uint32 const mailId = m->messageID;
        CharacterDatabase.BeginTransaction();
        CharacterDatabase.PExecute("DELETE FROM mail WHERE id = '%u'", mailId);
        CharacterDatabase.PExecute("DELETE FROM mail_items WHERE mail_id = '%u'", mailId);
        CharacterDatabase.CommitTransaction();
        player->RemoveMail(mailId);

        MailDraft draft;
        if (m->mailTemplateId)
            draft.SetMailTemplate(m->mailTemplateId, false);
        else
            draft.SetSubjectAndBodyId(m->subject, m->itemTextId);
        for (auto& mailItem : m->items)
        {
            if (Item* item = player->GetMItem(mailItem.item_guid))
                draft.AddItem(item);
            player->RemoveMItem(mailItem.item_guid);
        }
        draft.SetMoney(m->money).SendReturnToSender(player->GetSession()->GetAccountId(), m->receiverGuid, ObjectGuid(HIGHGUID_PLAYER, m->sender));
        delete m;
    }

    if (!toReturn.empty())
    {
        player->UpdateNextMailTimeAndUnreads();
        Tell(player, "Mail other players sent you has been returned to its senders.");
    }
}

// ---------------------------------------------------------------------------
// death
// ---------------------------------------------------------------------------

void HardcoreMgr::NoteKiller(Player* victim, Unit* killer)
{
    if (!victim->IsHardcore() || victim->InBattleGround())
        return;
    std::string name;
    if (!killer || killer == victim)
        name = "the world";
    else if (Player* owner = killer->GetBeneficiaryPlayer())
        name = owner->GetName();
    else
        name = killer->GetName();
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    m_pendingKiller[victim->GetGUIDLow()] = name;
}

void HardcoreMgr::OnPlayerDeath(Player* player)
{
    if (!m_enabled || player->InBattleGround())
        return;

    std::lock_guard<std::recursive_mutex> guard(m_lock);

    // a bot that dies in a hardcore dungeon group dies for real: it leaves the group
    if (!player->isRealPlayer())
    {
        Group* group = player->GetGroup();
        if (!group || group->IsBattleGroup())
            return;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->getSource();
            if (member && member != player && member->isRealPlayer() && member->IsHardcore() && member->GetLevel() < m_maxLevel)
            {
                m_pendingBotRemovals.emplace_back(player->GetGUIDLow(), group->GetId());
                m_barredBots.insert({ group->GetId(), player->GetGUIDLow() });
                break;
            }
        }
        return;
    }

    if (!player->IsHardcore() || player->IsHardcoreDead())
        return;

    HardcoreData* d = Find(player->GetGUIDLow());
    if (!d)
        return;
    d->dead = true;
    d->deathTime = time(nullptr);
    d->deathLevel = player->GetLevel();
    d->deathMap = player->GetMapId();
    d->deathZone = player->GetZoneId();
    auto killer = m_pendingKiller.find(d->guid);
    d->killer = killer != m_pendingKiller.end() ? killer->second : "";
    m_pendingKiller.erase(d->guid);
    Save(*d);
    ApplyToPlayer(player, d);
    sLog.outString("Hardcore: %s (guid %u) died at level %u in zone %u, killed by %s", player->GetName(), d->guid, d->deathLevel,
                   d->deathZone, d->killer.empty() ? "?" : d->killer.c_str());
}

bool HardcoreMgr::BlocksResurrection(Player* player) const
{
    return player && player->IsHardcoreDead() && !player->InBattleGround();
}

void HardcoreMgr::SendPermanentDeathNotice(Player* player) const
{
    Tell(player, "Your Hardcore journey has ended. Death is permanent: you cannot be resurrected.");
}

// ---------------------------------------------------------------------------
// grouping
// ---------------------------------------------------------------------------

bool HardcoreMgr::IsRestricted(Player const* player) const
{
    return m_enabled && player->GetHardcoreMode() != HARDCORE_MODE_NONE && player->GetLevel() < m_maxLevel;
}

bool HardcoreMgr::InDungeonZone(Player const* player) const
{
    Map const* map = player->GetMap();
    if (!map)
        return false;
    if (map->IsDungeon())
        return true;
    for (HardcoreEntrance const& e : m_entrances)
    {
        if (e.mapId != player->GetMapId())
            continue;
        float dx = player->GetPositionX() - e.x, dy = player->GetPositionY() - e.y, dz = player->GetPositionZ() - e.z;
        if (dx * dx + dy * dy + dz * dz <= m_entranceRadius * m_entranceRadius)
            return true;
    }
    return false;
}

bool HardcoreMgr::WindowActive(HardcoreData const& d, time_t now) const
{
    return d.groupWindowStart && now < d.groupWindowStart + time_t(m_windowSecs);
}

bool HardcoreMgr::WindowAvailable(HardcoreData const& d, time_t now) const
{
    return !d.groupWindowStart || now >= d.groupWindowStart + time_t(m_windowSecs + m_windowCooldownSecs);
}

// may `player` (restricted) be in a group with `partner` right now?
bool HardcoreMgr::PartnerAllowed(Player* player, Player* partner, bool dungeonZone, bool windowOpen) const
{
    if (player->IsHardcore())
    {
        if (!partner->isRealPlayer())
            return dungeonZone;
        return partner->IsHardcore();
    }
    // Self-Found only
    return dungeonZone || windowOpen;
}

bool HardcoreMgr::CanGroup(Player* inviter, Player* invitee, std::string& reason)
{
    if (!m_enabled)
        return true;

    std::lock_guard<std::recursive_mutex> guard(m_lock);
    time_t const now = time(nullptr);

    Group* group = inviter->GetGroup();
    if (group && group->IsBattleGroup())
        group = inviter->GetOriginalGroup();

    std::vector<Player*> members;                       // everyone already with the inviter
    members.push_back(inviter);
    if (group)
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* m = ref->getSource())
                if (m != inviter)
                    members.push_back(m);

    if (group && !invitee->isRealPlayer() && m_barredBots.count({ group->GetId(), invitee->GetGUIDLow() }))
    {
        reason = std::string(invitee->GetName()) + " has fallen in this group and cannot rejoin it.";
        return false;
    }

    auto check = [&](Player* restricted, Player* other, bool restrictedIsInvitee) -> bool
    {
        if (!IsRestricted(restricted) || restricted->IsHardcoreDead())
            return true;
        bool const dungeonZone = InDungeonZone(restricted);
        bool windowOpen = false;
        if (!restricted->IsHardcore())
            if (HardcoreData* d = Find(restricted->GetGUIDLow()))
                windowOpen = WindowActive(*d, now) || WindowAvailable(*d, now);
        if (PartnerAllowed(restricted, other, dungeonZone, windowOpen))
            return true;

        std::string who = restrictedIsInvitee ? std::string(restricted->GetName()) + " is" : "You are";
        if (restricted->IsHardcore())
        {
            if (!other->isRealPlayer())
                reason = who + " Hardcore: bots may only join a Hardcore group inside a dungeon or at its entrance.";
            else
                reason = who + " Hardcore and may only group with other Hardcore players outside of dungeons.";
        }
        else
            reason = who + " Self-Found and the open-world group window is spent. Groups are still possible inside a dungeon or at its entrance.";
        return false;
    };

    // the invitee against everyone in the group, and everyone in the group against the invitee
    for (Player* m : members)
    {
        if (!check(invitee, m, true))
            return false;
        if (!check(m, invitee, m != inviter))
        {
            if (m != inviter)
                reason = std::string(m->GetName()) + " in your group: " + reason;
            return false;
        }
    }
    return true;
}

void HardcoreMgr::OnGroupJoined(Player* player)
{
    if (!IsRestricted(player) || player->IsHardcore() || player->InBattleGround())
        return;
    if (InDungeonZone(player))
        return;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    time_t const now = time(nullptr);
    if (d && !WindowActive(*d, now) && WindowAvailable(*d, now))
    {
        d->groupWindowStart = now;
        d->windowWarned = 0;
        Save(*d);
        Tell(player, "Self-Found: your open-world group window has started. You may stay grouped outside of dungeons for "
             + FormatDuration(m_windowSecs) + ".");
    }
}

bool HardcoreMgr::CanQueueBattlegroundAsGroup(Player* player, std::string& reason)
{
    if (!m_enabled)
        return true;
    Group* group = player->GetGroup();
    if (!group)
        return true;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* m = ref->getSource();
        if (m && IsRestricted(m))
        {
            reason = std::string(m->GetName()) + " is on a Hardcore or Self-Found challenge and must queue for battlegrounds alone.";
            return false;
        }
    }
    return true;
}

bool HardcoreMgr::IsBotBarredFromGroup(Player* bot, Group* group) const
{
    if (!group || bot->isRealPlayer())
        return false;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    return m_barredBots.count({ group->GetId(), bot->GetGUIDLow() }) != 0;
}

// world thread: keep groups within the rules
void HardcoreMgr::Enforce(Player* player, time_t now)
{
    if (!player->IsInWorld() || player->InBattleGround() || player->IsHardcoreDead() || !IsRestricted(player))
        return;
    HardcoreData* d = Find(player->GetGUIDLow());
    if (!d)
        return;

    Group* group = player->GetGroup();
    if (!group || group->IsBattleGroup())
        return;

    bool const dungeonZone = InDungeonZone(player);

    if (!player->IsHardcore())
    {
        // Self-Found only: the open-world window
        if (dungeonZone)
            return;
        if (!WindowActive(*d, now))
        {
            if (WindowAvailable(*d, now))
            {
                d->groupWindowStart = now;
                d->windowWarned = 0;
                Save(*d);
                Tell(player, "Self-Found: your open-world group window has started. You may stay grouped outside of dungeons for "
                     + FormatDuration(m_windowSecs) + ".");
                return;
            }
            Tell(player, "Self-Found: your open-world group window is over, so you have left the group. Next window in "
                 + FormatDuration(d->groupWindowStart + m_windowSecs + m_windowCooldownSecs - now) + ".");
            group->RemoveMember(player->GetObjectGuid(), 0);
            return;
        }
        time_t const left = d->groupWindowStart + m_windowSecs - now;
        if (left <= 60 && d->windowWarned < 2)
        {
            d->windowWarned = 2;
            Tell(player, "Self-Found: 1 minute left in your open-world group window.");
        }
        else if (left <= 5 * 60 && d->windowWarned < 1)
        {
            d->windowWarned = 1;
            Tell(player, "Self-Found: 5 minutes left in your open-world group window.");
        }
        return;
    }

    // Hardcore
    std::vector<Player*> badBots;
    bool badReal = false;
    bool otherHardcoreNeedsBots = false;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* m = ref->getSource();
        if (!m || m == player)
            continue;
        if (!m->isRealPlayer())
        {
            if (!dungeonZone)
                badBots.push_back(m);
            continue;
        }
        if (!m->IsHardcore())
            badReal = true;
        else if (InDungeonZone(m))
            otherHardcoreNeedsBots = true;
    }

    if (badReal || (!badBots.empty() && otherHardcoreNeedsBots))
    {
        Tell(player, badReal ? "Hardcore: you may only group with other Hardcore players outside of dungeons, so you have left the group."
                             : "Hardcore: bots may only accompany you inside a dungeon or at its entrance, so you have left the group.");
        group->RemoveMember(player->GetObjectGuid(), 0);
        return;
    }
    if (!badBots.empty())
    {
        Tell(player, "Hardcore: bots may only accompany you inside a dungeon or at its entrance. They have left your group.");
        for (Player* bot : badBots)
        {
            if (!player->GetGroup())
                break;                                  // the group disbanded with the last removal
            player->GetGroup()->RemoveMember(bot->GetObjectGuid(), 0);
        }
    }
}

void HardcoreMgr::Update(uint32 diff)
{
    if (!m_enabled)
        return;
    m_sinceCheckMs += diff;
    if (m_sinceCheckMs < ENFORCE_INTERVAL_MS)
        return;
    m_sinceCheckMs = 0;

    std::lock_guard<std::recursive_mutex> guard(m_lock);
    time_t const now = time(nullptr);

    // bots that died in a hardcore group leave it
    for (auto const& removal : m_pendingBotRemovals)
    {
        Player* bot = sObjectMgr.GetPlayer(ObjectGuid(HIGHGUID_PLAYER, removal.first));
        if (!bot)
            continue;
        Group* group = bot->GetGroup();
        if (!group || group->GetId() != removal.second)
            continue;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* m = ref->getSource())
                if (m != bot && m->isRealPlayer() && m->IsHardcore())
                    Tell(m, std::string(bot->GetName()) + " has fallen and leaves the group. Hardcore companions do not return.");
        group->RemoveMember(bot->GetObjectGuid(), 0);
    }
    m_pendingBotRemovals.clear();

    // a group id is never reused while the server runs, but drop bars for groups that are gone
    if (!m_barredBots.empty())
        for (auto itr = m_barredBots.begin(); itr != m_barredBots.end();)
            itr = sObjectMgr.GetGroupById(itr->first) ? std::next(itr) : m_barredBots.erase(itr);

    std::vector<uint32> online(m_online.begin(), m_online.end());
    for (uint32 guidLow : online)
    {
        Player* player = sObjectMgr.GetPlayer(ObjectGuid(HIGHGUID_PLAYER, guidLow));
        if (!player)
            continue;

        // an alive character whose death is recorded (e.g. crash before the save) dies again
        if (player->IsHardcoreDead() && player->IsAlive() && player->IsInWorld() && !player->InBattleGround() && !player->IsBeingTeleported())
        {
            Unit::DealDamage(player, player, player->GetHealth(), nullptr, DIRECT_DAMAGE, SPELL_SCHOOL_MASK_NORMAL, nullptr, false);
            continue;
        }
        Enforce(player, now);
    }
}

// ---------------------------------------------------------------------------
// dungeons
// ---------------------------------------------------------------------------

bool HardcoreMgr::CanEnterDungeon(Player* player, uint32 mapId, uint32 instanceId, std::string& reason)
{
    if (!IsRestricted(player) || player->IsGameMaster() || m_dungeonLockSecs == 0)
        return true;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    time_t const now = time(nullptr);
    if (!d || d->dungeonLockUntil <= now)
        return true;
    if (instanceId && mapId == d->dungeonLockMap && instanceId == d->dungeonLockInstance)
        return true;                                    // walking back into the same run
    reason = "You have already entered a dungeon in the last " + FormatDuration(m_dungeonLockSecs) +
             ". You may enter another in " + FormatDuration(d->dungeonLockUntil - now) + ".";
    return false;
}

void HardcoreMgr::OnEnterDungeon(Player* player, Map* map)
{
    if (!IsRestricted(player) || player->IsGameMaster() || !map->IsDungeon() || m_dungeonLockSecs == 0)
        return;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(player->GetGUIDLow());
    time_t const now = time(nullptr);
    if (!d || d->dungeonLockUntil > now)
        return;
    d->dungeonLockUntil = now + m_dungeonLockSecs;
    d->dungeonLockMap = map->GetId();
    d->dungeonLockInstance = map->GetInstanceId();
    Save(*d);
    Tell(player, "This is your dungeon for the next " + FormatDuration(m_dungeonLockSecs) +
         ". You may leave and return to this same run, but not enter another dungeon until then.");
}

// ---------------------------------------------------------------------------
// self-found
// ---------------------------------------------------------------------------

bool HardcoreMgr::IsSelfFoundGuid(uint32 guidLow)
{
    if (!m_enabled)
        return false;
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(guidLow);
    return d && (d->mode & HARDCORE_MODE_SELFFOUND);
}

bool HardcoreMgr::BlocksTrade(Player* player, Player* other, std::string& reason) const
{
    if (!m_enabled)
        return false;
    if (player->IsSelfFound())
    {
        reason = "You are Self-Found and cannot trade.";
        return true;
    }
    if (other && other->IsSelfFound())
    {
        reason = std::string(other->GetName()) + " is Self-Found and cannot trade.";
        return true;
    }
    return false;
}

bool HardcoreMgr::BlocksRecall(Player* player, uint32 spellId) const
{
    if (!m_enabled || !player->IsHardcore() || (spellId != SPELL_HEARTHSTONE && spellId != SPELL_ASTRAL_RECALL))
        return false;
    for (AuraType type : { SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY })
        for (Aura const* aura : player->GetAurasByType(type))
            if (aura->GetId() != SPELL_LIGHT_OF_ELUNE)
                return true;
    return false;
}

// ---------------------------------------------------------------------------
// status and GM tools
// ---------------------------------------------------------------------------

std::string HardcoreMgr::DescribeStatus(uint32 guidLow)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(guidLow);
    if (!m_enabled)
        return "Hardcore challenges are disabled on this server.";
    if (!d)
        return "Not tracked (created before challenges were enabled): cannot sign up.";

    time_t const now = time(nullptr);
    std::string s;
    if (d->mode == HARDCORE_MODE_NONE)
        s = std::string("No challenge. ") + (d->eligible ? "Eligible to sign up at level 1." : "Not eligible (has been given something).");
    else
    {
        s = "Challenge:";
        if (d->mode & HARDCORE_MODE_HARDCORE)
            s += " Hardcore";
        if (d->mode & HARDCORE_MODE_SELFFOUND)
            s += " Self-Found";
        if (d->dead)
            s += ". FALLEN at level " + std::to_string(d->deathLevel) + (d->killer.empty() ? "" : " to " + d->killer);
        if (d->maxLevelTime)
            s += ". Reached level " + std::to_string(m_maxLevel) + ": grouping and dungeon limits lifted";
        else
        {
            s += ". Dungeon: " + (d->dungeonLockUntil > now ? "next one in " + FormatDuration(d->dungeonLockUntil - now) : std::string("available"));
            if ((d->mode & HARDCORE_MODE_SELFFOUND) && !(d->mode & HARDCORE_MODE_HARDCORE))
            {
                if (WindowActive(*d, now))
                    s += ". Group window: open, " + FormatDuration(d->groupWindowStart + m_windowSecs - now) + " left";
                else if (WindowAvailable(*d, now))
                    s += ". Group window: available";
                else
                    s += ". Group window: next in " + FormatDuration(d->groupWindowStart + m_windowSecs + m_windowCooldownSecs - now);
            }
        }
        s += ".";
    }
    if (d->ssfDropped)
        s += " (Self-Found dropped)";
    return s;
}

bool HardcoreMgr::GmRevive(uint32 guidLow)
{
    Player* player = sObjectMgr.GetPlayer(ObjectGuid(HIGHGUID_PLAYER, guidLow));
    {
        std::lock_guard<std::recursive_mutex> guard(m_lock);
        HardcoreData* d = Find(guidLow);
        if (!d || !d->dead)
            return false;
        d->dead = false;
        Save(*d);
        if (player)
            ApplyToPlayer(player, d);
    }
    if (player && !player->IsAlive())
    {
        player->ResurrectPlayer(1.0f);
        player->SpawnCorpseBones();
    }
    return true;
}

bool HardcoreMgr::GmReset(uint32 guidLow)
{
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData* d = Find(guidLow);
    if (!d)
        return false;
    d->dungeonLockUntil = 0;
    d->dungeonLockMap = 0;
    d->dungeonLockInstance = 0;
    d->groupWindowStart = 0;
    d->windowWarned = 0;
    Save(*d);
    return true;
}

bool HardcoreMgr::GmSetMode(uint32 guidLow, uint8 mode)
{
    Player* player = sObjectMgr.GetPlayer(ObjectGuid(HIGHGUID_PLAYER, guidLow));
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData& d = m_data[guidLow];
    d.guid = guidLow;
    d.mode = mode;
    if (mode && !d.signupTime)
        d.signupTime = time(nullptr);
    Save(d);
    if (player)
    {
        ApplyToPlayer(player, &d);
        if (mode)
            m_online.insert(guidLow);
        else
            m_online.erase(guidLow);
    }
    return true;
}

bool HardcoreMgr::GmSetEligible(uint32 guidLow, bool eligible)
{
    Player* player = sObjectMgr.GetPlayer(ObjectGuid(HIGHGUID_PLAYER, guidLow));
    std::lock_guard<std::recursive_mutex> guard(m_lock);
    HardcoreData& d = m_data[guidLow];
    d.guid = guidLow;
    d.eligible = eligible;
    Save(d);
    if (player)
        ApplyToPlayer(player, &d);
    return true;
}
