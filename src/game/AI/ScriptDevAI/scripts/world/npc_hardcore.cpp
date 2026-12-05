/* ScriptData
SDName: npc_hardcore
SD%Complete: 100
SDComment: Hardcore / Self-Found registrar (starting zones) and Watcher Fero / Watcher Morta (Ironforge, Undercity).
           Option labels live here; the spoken texts are npc_text 190101-190115 and can be edited in the database.
SDCategory: Custom
EndScriptData */

#include "AI/ScriptDevAI/include/sc_common.h"
#include "Hardcore/HardcoreMgr.h"

enum
{
    TEXT_REGISTRAR_GREETING     = 190101,
    TEXT_REGISTRAR_EXPLAIN      = 190102,
    TEXT_REGISTRAR_DONE         = 190104,
    TEXT_REGISTRAR_CLOSED       = 190105,

    TEXT_WATCHER_GREETING       = 190111,
    TEXT_WATCHER_STORIES        = 190112,
    TEXT_WATCHER_NOT_IRON       = 190113,
    TEXT_WATCHER_REMOVED        = 190114,
    TEXT_WATCHER_CONFIRM        = 190115,

    ACTION_EXPLAIN              = GOSSIP_ACTION_INFO_DEF + 1,
    ACTION_HARDCORE             = GOSSIP_ACTION_INFO_DEF + 2,
    ACTION_SELFFOUND            = GOSSIP_ACTION_INFO_DEF + 3,
    ACTION_BOTH                 = GOSSIP_ACTION_INFO_DEF + 4,
    ACTION_STATUS               = GOSSIP_ACTION_INFO_DEF + 5,
    ACTION_BACK                 = GOSSIP_ACTION_INFO_DEF + 6,

    ACTION_STORIES              = GOSSIP_ACTION_INFO_DEF + 11,
    ACTION_REMOVE               = GOSSIP_ACTION_INFO_DEF + 12,
    ACTION_REMOVE_YES           = GOSSIP_ACTION_INFO_DEF + 13,
    ACTION_REMOVE_NO            = GOSSIP_ACTION_INFO_DEF + 14,
};

// ---------------------------------------------------------------------------
// Registrar (placeholder name and texts)
// ---------------------------------------------------------------------------

static void SendRegistrarMenu(Player* player, Creature* creature)
{
    std::string reason;
    bool const canSignUp = sHardcoreMgr.CanSignUp(player, reason);

    player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "What are these challenges?", GOSSIP_SENDER_MAIN, ACTION_EXPLAIN);
    if (canSignUp)
    {
        player->ADD_GOSSIP_ITEM_EXTENDED(GOSSIP_ICON_BATTLE, "I will walk the Hardcore path.", GOSSIP_SENDER_MAIN, ACTION_HARDCORE,
            "Hardcore: if you die, you will never be resurrected. This cannot be undone. Begin?", 0, false);
        player->ADD_GOSSIP_ITEM_EXTENDED(GOSSIP_ICON_BATTLE, "I will be Self-Found.", GOSSIP_SENDER_MAIN, ACTION_SELFFOUND,
            "Self-Found: no trading, auction house or mail from other players. Only the Watchers in Ironforge and Undercity can release you. Begin?", 0, false);
        player->ADD_GOSSIP_ITEM_EXTENDED(GOSSIP_ICON_BATTLE, "I will walk the Hardcore path, Self-Found.", GOSSIP_SENDER_MAIN, ACTION_BOTH,
            "Hardcore and Self-Found: death is permanent, and you may not trade, use the auction house or receive mail from other players. Begin?", 0, false);
    }
    player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "Where do I stand?", GOSSIP_SENDER_MAIN, ACTION_STATUS);

    player->SEND_GOSSIP_MENU(sHardcoreMgr.IsEnabled() ? TEXT_REGISTRAR_GREETING : TEXT_REGISTRAR_CLOSED, creature->GetObjectGuid());
}

bool GossipHello_npc_hardcore_registrar(Player* player, Creature* creature)
{
    SendRegistrarMenu(player, creature);
    return true;
}

bool GossipSelect_npc_hardcore_registrar(Player* player, Creature* creature, uint32 /*sender*/, uint32 action)
{
    player->GetPlayerMenu()->ClearMenus();
    switch (action)
    {
        case ACTION_EXPLAIN:
            player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "Back.", GOSSIP_SENDER_MAIN, ACTION_BACK);
            player->SEND_GOSSIP_MENU(TEXT_REGISTRAR_EXPLAIN, creature->GetObjectGuid());
            return true;
        case ACTION_HARDCORE:
        case ACTION_SELFFOUND:
        case ACTION_BOTH:
        {
            uint8 mode = action == ACTION_HARDCORE ? HARDCORE_MODE_HARDCORE
                       : action == ACTION_SELFFOUND ? HARDCORE_MODE_SELFFOUND
                       : (HARDCORE_MODE_HARDCORE | HARDCORE_MODE_SELFFOUND);
            std::string reason;
            if (!sHardcoreMgr.SignUp(player, mode, reason))
            {
                ChatHandler(player).SendSysMessage(reason.c_str());
                player->CLOSE_GOSSIP_MENU();
                return true;
            }
            ChatHandler(player).SendSysMessage(sHardcoreMgr.DescribeStatus(player->GetGUIDLow()).c_str());
            player->SEND_GOSSIP_MENU(TEXT_REGISTRAR_DONE, creature->GetObjectGuid());
            return true;
        }
        case ACTION_STATUS:
        {
            std::string reason;
            if (!sHardcoreMgr.CanSignUp(player, reason) && player->GetHardcoreMode() == HARDCORE_MODE_NONE)
                ChatHandler(player).SendSysMessage(reason.c_str());
            ChatHandler(player).SendSysMessage(sHardcoreMgr.DescribeStatus(player->GetGUIDLow()).c_str());
            player->CLOSE_GOSSIP_MENU();
            return true;
        }
        case ACTION_BACK:
        default:
            SendRegistrarMenu(player, creature);
            return true;
    }
}

// ---------------------------------------------------------------------------
// Watcher Fero (Ironforge) / Watcher Morta (Undercity): release from Self-Found
// ---------------------------------------------------------------------------

static void SendWatcherMenu(Player* player, Creature* creature)
{
    if (!player->IsSelfFound() && !player->IsHardcore())
    {
        player->SEND_GOSSIP_MENU(sHardcoreMgr.HasDroppedSelfFound(player) ? TEXT_WATCHER_NOT_IRON : TEXT_WATCHER_GREETING, creature->GetObjectGuid());
        return;
    }
    player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "What do my stories tell?", GOSSIP_SENDER_MAIN, ACTION_STORIES);
    if (player->IsSelfFound())
        player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "Remove my self-found restrictions.", GOSSIP_SENDER_MAIN, ACTION_REMOVE);
    player->SEND_GOSSIP_MENU(TEXT_WATCHER_GREETING, creature->GetObjectGuid());
}

bool GossipHello_npc_hardcore_watcher(Player* player, Creature* creature)
{
    SendWatcherMenu(player, creature);
    return true;
}

bool GossipSelect_npc_hardcore_watcher(Player* player, Creature* creature, uint32 /*sender*/, uint32 action)
{
    player->GetPlayerMenu()->ClearMenus();
    switch (action)
    {
        case ACTION_STORIES:
            ChatHandler(player).SendSysMessage(sHardcoreMgr.DescribeStatus(player->GetGUIDLow()).c_str());
            player->SEND_GOSSIP_MENU(TEXT_WATCHER_STORIES, creature->GetObjectGuid());
            return true;
        case ACTION_REMOVE:
            player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "Yes I am.", GOSSIP_SENDER_MAIN, ACTION_REMOVE_YES);
            player->ADD_GOSSIP_ITEM(GOSSIP_ICON_CHAT, "Actually, I don't want to go through with this.", GOSSIP_SENDER_MAIN, ACTION_REMOVE_NO);
            player->SEND_GOSSIP_MENU(TEXT_WATCHER_CONFIRM, creature->GetObjectGuid());
            return true;
        case ACTION_REMOVE_YES:
            if (sHardcoreMgr.DropSelfFound(player))
            {
                ChatHandler(player).SendSysMessage("You are no longer Self-Found. This cannot be undone.");
                player->SEND_GOSSIP_MENU(TEXT_WATCHER_REMOVED, creature->GetObjectGuid());
            }
            else
                player->CLOSE_GOSSIP_MENU();
            return true;
        case ACTION_REMOVE_NO:
        default:
            player->CLOSE_GOSSIP_MENU();
            return true;
    }
}

void AddSC_npc_hardcore()
{
    Script* newScript = new Script;
    newScript->Name = "npc_hardcore_registrar";
    newScript->pGossipHello = &GossipHello_npc_hardcore_registrar;
    newScript->pGossipSelect = &GossipSelect_npc_hardcore_registrar;
    newScript->RegisterSelf(false);

    newScript = new Script;
    newScript->Name = "npc_hardcore_watcher";
    newScript->pGossipHello = &GossipHello_npc_hardcore_watcher;
    newScript->pGossipSelect = &GossipSelect_npc_hardcore_watcher;
    newScript->RegisterSelf(false);
}
