/*
 * .hardcore chat commands: status for players, test and recovery tools for GMs.
 */

#include "Chat/Chat.h"
#include "Entities/Player.h"
#include "Globals/ObjectMgr.h"
#include "Hardcore/HardcoreMgr.h"

namespace
{
    bool ResolveTarget(ChatHandler* handler, char** args, ObjectGuid& guid, std::string& name)
    {
        Player* target = nullptr;
        if (!handler->ExtractPlayerTarget(args, &target, &guid, &name))
            return false;
        if (target)
        {
            guid = target->GetObjectGuid();
            name = target->GetName();
        }
        return true;
    }
}

bool ChatHandler::HandleHardcoreStatusCommand(char* args)
{
    ObjectGuid guid;
    std::string name;
    if (args && *args && GetAccessLevel() > SEC_PLAYER)
    {
        if (!ResolveTarget(this, &args, guid, name))
            return false;
    }
    else
    {
        Player* player = m_session ? m_session->GetPlayer() : nullptr;
        if (!player)
            return false;
        guid = player->GetObjectGuid();
        name = player->GetName();
    }
    PSendSysMessage("%s: %s", name.c_str(), sHardcoreMgr.DescribeStatus(guid.GetCounter()).c_str());
    return true;
}

bool ChatHandler::HandleHardcoreReviveCommand(char* args)
{
    ObjectGuid guid;
    std::string name;
    if (!ResolveTarget(this, &args, guid, name))
        return false;
    if (!sHardcoreMgr.GmRevive(guid.GetCounter()))
    {
        PSendSysMessage("%s is not a fallen Hardcore character.", name.c_str());
        SetSentErrorMessage(true);
        return false;
    }
    PSendSysMessage("%s may live again (resurrected now if online).", name.c_str());
    return true;
}

bool ChatHandler::HandleHardcoreResetCommand(char* args)
{
    ObjectGuid guid;
    std::string name;
    if (!ResolveTarget(this, &args, guid, name))
        return false;
    if (!sHardcoreMgr.GmReset(guid.GetCounter()))
    {
        PSendSysMessage("%s has no Hardcore record.", name.c_str());
        SetSentErrorMessage(true);
        return false;
    }
    PSendSysMessage("%s: dungeon lockout and Self-Found group window cleared.", name.c_str());
    return true;
}

bool ChatHandler::HandleHardcoreSetCommand(char* args)
{
    ObjectGuid guid;
    std::string name;
    if (!ResolveTarget(this, &args, guid, name))
        return false;
    char* modeStr = ExtractLiteralArg(&args);
    if (!modeStr)
        return false;
    std::string m = modeStr;
    uint8 mode;
    if (m == "none")      mode = HARDCORE_MODE_NONE;
    else if (m == "hc")   mode = HARDCORE_MODE_HARDCORE;
    else if (m == "ssf")  mode = HARDCORE_MODE_SELFFOUND;
    else if (m == "both") mode = HARDCORE_MODE_HARDCORE | HARDCORE_MODE_SELFFOUND;
    else
        return false;
    sHardcoreMgr.GmSetMode(guid.GetCounter(), mode);
    PSendSysMessage("%s: %s", name.c_str(), sHardcoreMgr.DescribeStatus(guid.GetCounter()).c_str());
    return true;
}

bool ChatHandler::HandleHardcoreEligibleCommand(char* args)
{
    ObjectGuid guid;
    std::string name;
    if (!ResolveTarget(this, &args, guid, name))
        return false;
    char* valueStr = ExtractLiteralArg(&args);
    if (!valueStr)
        return false;
    std::string v = valueStr;
    if (v != "on" && v != "off")
        return false;
    bool const value = v == "on";
    sHardcoreMgr.GmSetEligible(guid.GetCounter(), value);
    PSendSysMessage("%s: %s", name.c_str(), sHardcoreMgr.DescribeStatus(guid.GetCounter()).c_str());
    return true;
}
