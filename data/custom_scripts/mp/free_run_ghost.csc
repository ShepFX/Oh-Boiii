// Draws the ghost of a recorded Free Run. It only exists on this player's screen, so it can't change a run
#using scripts\shared\callbacks_shared;
#using scripts\shared\duplicaterender_mgr;
#using scripts\shared\system_shared;
#using scripts\shared\abilities\gadgets\_gadget_clone_render;

#insert scripts\shared\shared.gsh;

#using_animtree("all_player");

#define GHOST_CENTER	VectorScale((0, 0, 1), 40)
#define GHOST_NEAR		70			// Hidden this close to the camera, or it would block the view

#namespace free_run_ghost;

REGISTER_SYSTEM("free_run_ghost", &__init__, undefined)

function __init__()
{
	if (GetDvarString("g_gametype") != "fr")
		return;

	// In the same order as the client's list
	level.free_run_ghost_anims = array(
		"pb_stand_alert_pistol",
		"pb_pistol_run_fast",
		"pb_combatrun_back_loop_pistol",
		"pb_combatrun_left_loop_pistol",
		"pb_combatrun_right_loop_pistol",
		"pb_pistol_sprint",
		"pb_crouch_alert_pistol",
		"pb_pistol_crouch_walk_f",
		"pb_rifle_run_slide",
		"pb_runjump_takeoff_pistol",
		"pb_pistol_standjump_fall_loop",
		"pb_pistol_doublejump_loop",
		"pb_pistol_wall_run_l_loop",
		"pb_pistol_wall_run_r_loop",
		"pb_rifle_mantle_over_high_75",
		"pb_rifle_swim_idle",
		"pb_rifle_swim_move_f",
		"pb_rifle_ladder_climb_up"
	);
	callback::on_localclient_connect(&draw_ghost);
}

function draw_ghost(localClientNum)
{
	// The game connects again after a map restart
	level notify("draw_free_run_ghost");
	level endon("draw_free_run_ghost");
	if (isdefined(level.free_run_ghost))
		level.free_run_ghost Delete();
	level.free_run_ghost = undefined;

	while (true)
	{
		WAIT_CLIENT_FRAME;	// Every drawn frame, at any FPS
		move = FreeRunGhostMove();
		if (move < 0)
		{
			if (isdefined(level.free_run_ghost))
				level.free_run_ghost Delete();
			level.free_run_ghost = undefined;
			continue;
		}

		origin = FreeRunGhostOrigin();
		if (!isdefined(level.free_run_ghost))
			level.free_run_ghost = spawn_ghost(localClientNum, origin);
		ghost = level.free_run_ghost;
		if (!isdefined(ghost))
			continue;

		ghost.origin = origin;
		ghost.angles = (0, FreeRunGhostYaw(), 0);
		if (!(ghost HasDObj(localClientNum)))
			continue;	// Can't be animated yet
		if (!ghost.is_see_through)
			ghost make_see_through(localClientNum);
		ghost play_movement(level.free_run_ghost_anims[move]);
		ghost show_from_afar(Distance(origin + GHOST_CENTER, GetLocalClientEyePos(localClientNum)) > GHOST_NEAR);
	}
}

// Looks like the player's own specialist, with the effect of Reaper's clones
function spawn_ghost(localClientNum, origin)
{
	player = GetLocalPlayer(localClientNum);
	if (!isdefined(player))
		return undefined;

	mode = CurrentSessionMode();
	character = player GetCharacterBodyType();
	body = GetCharacterBodyModel(character, GetEquippedBodyIndexForHero(localClientNum, mode, character), mode);
	if (!isdefined(body))
		body = GetCharacterBodyModel(character, 0, mode);
	if (!isdefined(body))
		return undefined;

	ghost = Spawn(localClientNum, origin, "script_model");
	if (!isdefined(ghost))
		return undefined;

	ghost SetHighDetail(1);
	ghost SetModel(body);
	helmet = GetCharacterHelmetModel(character, GetEquippedHelmetIndexForHero(localClientNum, mode, character), mode);
	if (isdefined(helmet))
		ghost Attach(helmet, "");
	head = GetCharacterHeadModel(GetEquippedHeadIndexForHero(localClientNum, mode), mode);
	if (isdefined(head))
		ghost Attach(head, "");
	ghost NotSolid();
	ghost UseAnimTree(#animtree);
	ghost.is_see_through = false;
	ghost.is_shown = true;
	return ghost;
}

function make_see_through(localClientNum)
{
	self.is_see_through = true;
	self duplicate_render::update_dr_flag(localClientNum, "clone_ally_on", 1);
	self thread gadget_clone_render::transition_shader(localClientNum);
}

function play_movement(animation)
{
	if (isdefined(self.movement) && self.movement == animation)
		return;
	if (isdefined(self.movement))
		self ClearAnim(self.movement, 0.2);
	self SetAnimRestart(animation, 1, 0.2, 1);
	self.movement = animation;
}

function show_from_afar(is_far)
{
	if (self.is_shown == is_far)
		return;
	self.is_shown = is_far;
	if (is_far)
		self Show();
	else
		self Hide();
}
