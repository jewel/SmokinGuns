/*
===========================================================================
Bank Robbery objectives for bots, see ai_br.c

Released under the GNU General Public License, version 2 or later.
===========================================================================
*/

extern vmCvar_t bot_br_objectives;
extern vmCvar_t bot_br_debug;
extern vmCvar_t bot_br_vault;
extern vmCvar_t bot_br_talk;

qboolean BotBR_LongTermGoal(bot_state_t *bs, bot_goal_t *goal);
void BotBR_Actions(bot_state_t *bs);
qboolean BotBR_HitBreakable(bot_state_t *bs, int entnum);
qboolean BotBR_Hidden(bot_state_t *bs);
int BotBR_WantsToRetreat(bot_state_t *bs);
int BotBR_WantsToChase(bot_state_t *bs);
qboolean BotBR_HoldsPost(bot_state_t *bs);
qboolean BotBR_FightsOnTheRun(bot_state_t *bs);
qboolean BotBR_WalksByGraph(bot_state_t *bs);
qboolean BotBR_IgnoresNoise(bot_state_t *bs);
qboolean BotBR_SneaksPast(bot_state_t *bs, int enemy);
void BotBR_RegisterCvars(void);
void BotBR_UpdateCvars(void);

// what a robber is up to with a stick of dynamite
enum {
	BRS_NONE,
	BRS_EQUIP,		// switching to dynamite
	BRS_LIGHT,		// lighting the fuse
	BRS_THROWN,		// backing off until it goes off
	BRS_RELEASE,	// throw pressed, still aiming until the stick leaves the hand
};

qboolean BotBR_Playing(bot_state_t *bs);
qboolean BotBR_IsRobber(bot_state_t *bs);
int BotBR_GoldCarrier(void);
qboolean BotBR_VaultIsOpen(int money);
int BotBR_TeamSeed(bot_state_t *bs);
qboolean BotBR_HasDynamite(playerState_t *ps);
qboolean BotBR_SafeFrom(vec3_t blast, vec3_t p, int ignore);
qboolean BotBR_FindDanger(bot_state_t *bs, vec3_t where, int *ignore);
qboolean BotBR_OwnDynamiteFlying(bot_state_t *bs);
void BotBR_PutAwayDynamite(bot_state_t *bs);

// ai_rob.c
qboolean Rob_Init(void);
void Rob_Prepare(void);
qboolean Rob_Valid(void);
void Rob_Actions(bot_state_t *bs);
qboolean Rob_Begin(bot_state_t *bs);
qboolean Rob_GuardWalk(bot_state_t *bs);
qboolean Rob_GuardBusy(bot_state_t *bs);
void Rob_Wait(bot_state_t *bs);
void Rob_Fighting(bot_state_t *bs);
qboolean Rob_FightStep(bot_state_t *bs, const vec3_t dir);
int Rob_Node(bot_state_t *bs);
void Rob_Quiet(bot_state_t *bs, qboolean quiet);
void Rob_SetPath(bot_state_t *bs, const unsigned short *time, int node);
int Rob_Vaults(void);

// ai_guard.c
void Guard_Prepare(void);
qboolean Guard_Valid(void);
void Guard_Actions(bot_state_t *bs);
qboolean Guard_KnowsGoldIsOut(bot_state_t *bs);
