// Reports each Free Run to the client, which sends good times to the leaderboard and keeps the best run as a ghost
#using scripts\shared\callbacks_shared;
#using scripts\shared\clientfield_shared;
#using scripts\shared\system_shared;

#insert scripts\shared\shared.gsh;
#insert scripts\mp\gametypes\fr.gsh;

// In the same order as the client's list
#define MOVE_STAND				0
#define MOVE_RUN				1
#define MOVE_RUN_BACK			2
#define MOVE_RUN_LEFT			3
#define MOVE_RUN_RIGHT			4
#define MOVE_SPRINT				5
#define MOVE_CROUCH				6
#define MOVE_CROUCH_WALK		7
#define MOVE_SLIDE				8
#define MOVE_JUMP				9
#define MOVE_FALL				10
#define MOVE_DOUBLE_JUMP		11
#define MOVE_WALL_RUN_LEFT		12
#define MOVE_WALL_RUN_RIGHT		13
#define MOVE_MANTLE				14
#define MOVE_SWIM				15
#define MOVE_SWIM_FORWARD		16
#define MOVE_LADDER				17

#define MOVE_MIN_SPEED			20	// Slower than this is standing still

#namespace free_run_times;

REGISTER_SYSTEM("free_run_times", &__init__, undefined)

function __init__()
{
	if (IsDedicated() || GetDvarString("g_gametype") != "fr")
		return;

	callback::on_connect(&on_player_connect);
}

function on_player_connect()
{
	self thread watch_run();
	self thread watch_finishes();
}

// Nothing is notified when a run starts, and starting over sets a new start time
function watch_run()
{
	self endon("disconnect");
	FreeRunStopped();
	last_start = undefined;
	last_state = undefined;
	while (true)
	{
		WAIT_SERVER_FRAME;
		if (!isdefined(level.frgame) || !isdefined(level.frgame.trackstarttime))
			continue;

		state = level clientfield::get("freerun_state");
		if (state == FR_STATE_PRESTART && isdefined(last_state) && last_state != state)
			FreeRunStopped();
		last_state = state;
		if (state != FR_STATE_RUNNING)
			continue;

		start = level.frgame.trackstarttime;
		if (!isdefined(last_start) || last_start != start)
		{
			last_start = start;
			FreeRunStarted();
		}
		FreeRunFrame(GetTime() - start, self.origin, self GetPlayerAngles(), self get_movement());
	}
}

function watch_finishes()
{
	self endon("disconnect");
	while (true)
	{
		level waittill("finished_track");
		FreeRunFinished(level clientfield::get("freerun_finishTime"), level.frgame.faults, level.frgame.userspawns, level.frgame.bulletpenalty);
	}
}

function get_movement()
{
	velocity = self GetVelocity();
	angles = (0, self GetPlayerAngles()[1], 0);
	forward = VectorDot(velocity, AnglesToForward(angles));
	right = VectorDot(velocity, AnglesToRight(angles));
	moving = Length((velocity[0], velocity[1], 0)) > MOVE_MIN_SPEED;

	if (self IsPlayerSwimming())
		return (moving ? MOVE_SWIM_FORWARD : MOVE_SWIM);
	if (self IsOnLadder())
		return MOVE_LADDER;
	if (self IsMantling())
		return MOVE_MANTLE;
	if (self IsWallRunning())
	{
		// The normal points away from the wall
		on_left = VectorDot(self GetWallRunWallNormal(), AnglesToRight(angles)) > 0;
		return (on_left ? MOVE_WALL_RUN_LEFT : MOVE_WALL_RUN_RIGHT);
	}
	if (self IsSliding())
		return MOVE_SLIDE;
	if (self IsDoubleJumping())
		return MOVE_DOUBLE_JUMP;
	if (!self IsOnGround())
		return (velocity[2] > 0 ? MOVE_JUMP : MOVE_FALL);
	if (self GetStance() != "stand")
		return (moving ? MOVE_CROUCH_WALK : MOVE_CROUCH);
	if (!moving)
		return MOVE_STAND;
	if (self IsSprinting())
		return MOVE_SPRINT;
	if (Abs(forward) >= Abs(right))
		return (forward > 0 ? MOVE_RUN : MOVE_RUN_BACK);
	return (right > 0 ? MOVE_RUN_RIGHT : MOVE_RUN_LEFT);
}
