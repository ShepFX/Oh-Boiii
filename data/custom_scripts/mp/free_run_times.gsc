// Reports each Free Run to the client, which sends good times to the leaderboard
#using scripts\shared\callbacks_shared;
#using scripts\shared\clientfield_shared;
#using scripts\shared\system_shared;

#insert scripts\shared\shared.gsh;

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
	self thread watch_starts();
	self thread watch_finishes();
}

// Nothing is notified when a run starts, and starting over sets a new start time
function watch_starts()
{
	self endon("disconnect");
	last_start = undefined;
	while (true)
	{
		WAIT_SERVER_FRAME;
		if (!isdefined(level.frgame) || !isdefined(level.frgame.trackstarttime))
			continue;
		if (level clientfield::get("freerun_state") != 1)
			continue;
		if (isdefined(last_start) && last_start == level.frgame.trackstarttime)
			continue;
		last_start = level.frgame.trackstarttime;
		FreeRunStarted();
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
