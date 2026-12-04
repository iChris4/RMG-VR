#include <algorithm>
#include <cstring>
#include "DebugDump.h"
#include "RSP.h"
#include "RDP.h"
#include "N64.h"
#include "uCodes/F3D.h"
#include "uCodes/Turbo3D.h"
#include "uCodes/T3DUX.h"
#include "VI.h"
#include "Combiner.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FrameBufferInfo.h"
#include "GBI.h"
#include "PluginAPI.h"
#include "Config.h"
#include "TextureFilterHandler.h"
#include "DisplayWindow.h"
#include "VR/StereoFrames.h"
#include "VR/VRPresenter.h"
#include "VR/VRStereo.h"

using namespace std;

#define SP_STATUS_HALT 0x0001
#define SP_STATUS_BROKE 0x0002
#define SP_STATUS_TASKDONE 0x0200

RSPInfo		RSP;

static
void _ProcessDList()
{
	while (!RSP.halt) {
		if ((RSP.PC[RSP.PCi] + 8) > RDRAMSize) {
#ifdef DEBUG_DUMP
			if ((config.debug.dumpMode & DEBUG_DETAIL) != 0)
				DebugMsg(DEBUG_DETAIL | DEBUG_ERROR, "// Attempting to execute RSP command at invalid RDRAM location\n");
			else if ((config.debug.dumpMode & DEBUG_NORMAL) != 0)
				DebugMsg(DEBUG_NORMAL | DEBUG_ERROR, "Attempting to execute RSP command at invalid RDRAM location\n");
			else if ((config.debug.dumpMode & DEBUG_LOW) != 0)
				DebugMsg(DEBUG_LOW | DEBUG_ERROR, "ATTEMPTING TO EXECUTE RSP COMMAND AT INVALID RDRAM LOCATION\n");
#endif
			break;
		}

		RSP.w0 = *(u32*)&RDRAM[RSP.PC[RSP.PCi]];
		RSP.w1 = *(u32*)&RDRAM[RSP.PC[RSP.PCi] + 4];
		RSP.cmd = _SHIFTR(RSP.w0, 24, 8);

#ifdef DEBUG_DUMP
		DebugMsg(DEBUG_LOW, "0x%08lX: CMD=0x%02lX W0=0x%08lX W1=0x%08lX\n", RSP.PC[RSP.PCi], _SHIFTR(RSP.w0, 24, 8), RSP.w0, RSP.w1);
#endif

		RSP.PC[RSP.PCi] += 8;
		u32 pci = RSP.PCi;
		if (RSP.count == 1)
			--pci;
		RSP.nextCmd = _SHIFTR(*(u32*)&RDRAM[RSP.PC[pci]], 24, 8);

		GBI.cmd[RSP.cmd](RSP.w0, RSP.w1);
		RSP_CheckDLCounter();
	}
}

static
void _ProcessDListFactor5()
{
	// Lemmy's note: read first 64 bits of this dlist
	RSP.F5DL[0] = _SHIFTR(*(u32*)&RDRAM[RSP.PC[0]], 0, 24);
	RSP.PC[0] += 8;

	static u32 vAddrToClear[7] = { 0x11C >> 2, 0x120 >> 2, 0x124 >> 2, 0x37C >> 2,
		0x58C >> 2, 0x5B0 >> 2, 0x5B4 >> 2};
	u32 * pDmem32 = reinterpret_cast<u32*>(DMEM);
	for (u32 i = 0; i < 7; ++i)
		pDmem32[vAddrToClear[i]] = 0U;

	while (!RSP.halt) {
		if ((RSP.PC[RSP.PCi] + 8) > RDRAMSize) {
			break;
		}

		RSP.w0 = *(u32*)&RDRAM[RSP.PC[RSP.PCi]];
		RSP.w1 = *(u32*)&RDRAM[RSP.PC[RSP.PCi] + 4];
		RSP.cmd = _SHIFTR(RSP.w0, 24, 8);

#ifdef DEBUG_DUMP
		DebugMsg(DEBUG_LOW, "0x%08lX: CMD=0x%02lX W0=0x%08lX W1=0x%08lX\n", RSP.PC[RSP.PCi], _SHIFTR(RSP.w0, 24, 8), RSP.w0, RSP.w1);
#endif

		RSP.nextCmd = _SHIFTR(*(u32*)&RDRAM[RSP.PC[RSP.PCi] + 8], 24, 8);

		GBI.cmd[RSP.cmd](RSP.w0, RSP.w1);
		RSP.PC[RSP.PCi] += 8;
		RSP_CheckDLCounter();
	}
}

void RSP_CheckDLCounter()
{
	if (RSP.count != -1) {
		--RSP.count;
		if (RSP.count == 0) {
			RSP.count = -1;
			--RSP.PCi;
			DebugMsg(DEBUG_NORMAL, "End of DL\n");
		}
	}
}

// One walk of the display list, from the state the RSP task left in DMEM. Split
// out so a stereo frame can walk the same list once per eye.
static
void _runDisplayList()
{
	if (RSP.infloop) {
		RSP.infloop = false;
		RSP.halt = false;
	} else {
		if (*REG.VI_ORIGIN != VI.lastOrigin) {
			VI_UpdateSize();
			dwnd().updateScale();
		}

		RSP.PC[0] = *(u32*)&DMEM[0x0FF0];
		RSP.PCi = 0;
		RSP.count = -1;

		RSP.halt = false;
		RSP.busy = true;

		gSP.matrix.stackSize = min( 32U, *(u32*)&DMEM[0x0FE4] >> 6 );
		if (gSP.matrix.stackSize == 0)
			gSP.matrix.stackSize = 32;
		gSP.matrix.modelViewi = 0;
		gSP.status[0] = gSP.status[1] = gSP.status[2] = gSP.status[3] = 0;
		gSP.geometryMode = 0U;
		memset(&gSP.lookat, 0, sizeof(gSPInfo::lookat));
		gSP.lookat.xyz[0][Y] = gSP.lookat.xyz[1][X] = 1.0f;
		memset(&gSP.lights, 0, sizeof(gSPInfo::lights));
		gSP.ao = { 1.f, 0.625f, 0 };
		gSP.attrOffset = { 0x0100, -0x0100 };
		gSP.fresnel = {};
		gSP.alphaCompareCull = {};
		gSP.changed |= CHANGED_MATRIX | CHANGED_LIGHT | CHANGED_LOOKAT | CHANGED_GEOMETRYMODE;
		gSP.tri_num = 0;
		gSP.cbfd.advancedLighting = false;
		gDP.changed &= ~CHANGED_CPU_FB_WRITE;
		gDPSetTexturePersp(G_TP_PERSP);

		// Get the start of the display list and the length of it
		const u32 dlist_start = *(u32*)(DMEM + 0xFF0);
		const u32 dlist_length = *(u32*)(DMEM + 0xFF4);
		DebugMsg(DEBUG_NORMAL, "--- NEW DLIST --- ucode: %d, fbuf: %08lx, fbuf_width: %d, dlist start: %08lx, dlist_length: %d, x_scale: %f, y_scale: %f\n",
			GBI.getMicrocodeType(), *REG.VI_ORIGIN, *REG.VI_WIDTH, dlist_start, dlist_length, (*REG.VI_X_SCALE & 0xFFF) / 1024.0f, (*REG.VI_Y_SCALE & 0xFFF) / 1024.0f);

		u32 uc_start = *(u32*)&DMEM[0x0FD0];
		u32 uc_dstart = *(u32*)&DMEM[0x0FD8];
		u32 uc_dsize = *(u32*)&DMEM[0x0FDC];

		if ((uc_start != RSP.uc_start) || (uc_dstart != RSP.uc_dstart))
			gSPLoadUcodeEx(uc_start, uc_dstart, uc_dsize);

		depthBufferList().setCleared(false);

		if (GBI.getMicrocodeType() == ZSortBOSS) {
			RSP.PC[1] = *(u32*)&DMEM[0xff8];
			*REG.SP_STATUS &= ~0x300;  // clear sig1 | sig2
			*REG.SP_STATUS |= 0x800;   // set sig4
		}
	}

	switch (GBI.getMicrocodeType()) {
	case Turbo3D:
		RunTurbo3D();
		break;
	case T3DUX:
		RunT3DUX();
		break;
	case F5Rogue:
	case F5Indi_Naboo:
		_ProcessDListFactor5();
		break;
	default:
		_ProcessDList();
		break;
	}
}

namespace {

// The state a display list starts from. The second (right eye) walk must start
// where the first one did, not where it ended: lists can rely on the state an
// earlier list left behind. gSP and gDP only point into gDP.tiles, which does
// not move, so they can be copied as a whole.
struct StereoReplayState
{
	u8 dmem[0x1000];
	u64 tmem[512];
	gSPInfo sp;
	gDPInfo dp;
	u32 colorImageAddress;
};

StereoReplayState g_replayState;

void _saveReplayState()
{
	memcpy(g_replayState.dmem, DMEM, sizeof(g_replayState.dmem));
	memcpy(g_replayState.tmem, TMEM, sizeof(g_replayState.tmem));
	memcpy(&g_replayState.sp, &gSP, sizeof(gSPInfo));
	memcpy(&g_replayState.dp, &gDP, sizeof(gDPInfo));
	FrameBuffer * pCurrent = frameBufferList().getCurrent();
	g_replayState.colorImageAddress = pCurrent != nullptr ? pCurrent->m_startAddress : 0;
}

void _restoreReplayState()
{
	memcpy(DMEM, g_replayState.dmem, sizeof(g_replayState.dmem));
	memcpy(TMEM, g_replayState.tmem, sizeof(g_replayState.tmem));
	memcpy(&gSP, &g_replayState.sp, sizeof(gSPInfo));
	memcpy(&gDP, &g_replayState.dp, sizeof(gDPInfo));

	// The GPU state is still the one the first walk ended with
	gSP.changed |= CHANGED_VIEWPORT | CHANGED_MATRIX | CHANGED_TEXTURE | CHANGED_GEOMETRYMODE
		| CHANGED_FOGPOSITION | CHANGED_LIGHT | CHANGED_LOOKAT | CHANGED_TEXTURESCALE | CHANGED_HW_LIGHT;
	gDP.changed |= CHANGED_RENDERMODE | CHANGED_CYCLETYPE | CHANGED_SCISSOR | CHANGED_TMEM | CHANGED_TILE
		| CHANGED_REJECT_BOX | CHANGED_COMBINE | CHANGED_ALPHACOMPARE | CHANGED_FOGCOLOR | CHANGED_BLENDCOLOR
		| CHANGED_FB_TEXTURE;

	// Draw into the color image the first walk started with
	FrameBuffer * pCurrent = frameBufferList().getCurrent();
	if (g_replayState.colorImageAddress != 0 &&
		(pCurrent == nullptr || pCurrent->m_startAddress != g_replayState.colorImageAddress)) {
		FrameBuffer * pStart = frameBufferList().getBuffer(g_replayState.colorImageAddress);
		if (pStart != nullptr) {
			frameBufferList().setCurrent(pStart);
			frameBufferList().setCurrentDrawBuffer();
		}
	}
}

} // namespace

void RSP_ProcessDList()
{
	RSP.LLE = false;

	if (ConfigOpen || dwnd().isResizeWindow()) {
		*REG.MI_INTR |= MI_INTR_DP;
		CheckInterrupts();
		return;
	}

	// VR: the list is walked once per eye. It lives in RDRAM and the CPU does
	// not run in between; the right eye walk, which runs last, leaves the state
	// a single walk would have left.
	vr::Stereo & stereo = vr::Stereo::get();
	vr::Presenter & presenter = vr::Presenter::get();
	presenter.beginDisplayList();
	const bool resuming = RSP.infloop;
	const u32 passes = stereo.isEnabled() && !resuming ? 2U : 1U;
	if (passes == 2)
		_saveReplayState();

	for (u32 pass = 0; pass < passes; ++pass) {
		if (pass == 1)
			_restoreReplayState();
		stereo.setEye(passes == 1 ? vr::Eye::Mono : (pass == 0 ? vr::Eye::Left : vr::Eye::Right));
		if (presenter.tracing()) {
			FrameBuffer * pCurrent = frameBufferList().getCurrent();
			presenter.trace(" walk %s%s, starting in %08x", passes == 1 ? "mono" : (pass == 0 ? "left" : "right"),
				resuming ? " (resumed)" : "", pCurrent != nullptr ? pCurrent->m_startAddress : 0);
		}
		vr::StereoFrames & stereoFrames = vr::StereoFrames::get();
		stereoFrames.setCapturing(passes == 2 && pass == 0);
		// The left eye walk goes on from the left eye's picture
		stereoFrames.enterLeftEye(frameBufferList().getCurrent());
		_runDisplayList();
		// A background still in the picture goes into the eye's view now
		stereo.finishBackground();
		if (passes == 2 && pass == 0) {
			if (RSP.infloop) {
				// The list waits for the CPU: finish it as a single walk
				presenter.trace(" the list waits for the CPU: no right eye walk");
				stereoFrames.abandonLeftEyeWalk();
				stereoFrames.setCapturing(false);
				break;
			}
			// The right eye draws into the same buffers: keep the left eye's
			// pictures and put the right eye's back
			stereoFrames.endLeftEyeWalk();
		}
		stereoFrames.setCapturing(false);
	}
	stereo.setEye(vr::Eye::Mono);

	if (RSP.infloop && REG.SP_STATUS) {
		*REG.SP_STATUS &= ~(SP_STATUS_TASKDONE | SP_STATUS_HALT | SP_STATUS_BROKE);
		return;
	}

	if (config.frameBufferEmulation.copyDepthToRDRAM != Config::cdDisable) {
		if ((config.generalEmulation.hacks & hack_rectDepthBufferCopyCBFD) != 0) {
			; // do nothing
		} else if ((config.generalEmulation.hacks & hack_rectDepthBufferCopyPD) != 0) {
			if (rectDepthBufferCopyFrame == dwnd().getBuffersSwapCount())
				FrameBuffer_CopyDepthBuffer(gDP.colorImage.address);
		} else if (!FBInfo::fbInfo.isSupported())
			FrameBuffer_CopyDepthBuffer(gDP.colorImage.address);
	}

	RSP.busy = false;
	gDP.changed |= CHANGED_COLORBUFFER;
}

static
void RSP_SetDefaultState()
{
	memset(&gSP, 0, sizeof(gSPInfo));

	gSPTexture(1.0f, 1.0f, 0, 0, TRUE);
	gDP.loadTile = &gDP.tiles[7];
	gSP.textureTile[0] = &gDP.tiles[0];
	gSP.textureTile[1] = &gDP.tiles[1];
	gSP.lookat.xyz[0][Y] = gSP.lookat.xyz[1][X] = 1.0f;
	gSP.lookatEnable = true;

	gSP.objRendermode = 0;

	for (int i = 0; i < 4; i++)
	for (int j = 0; j < 4; j++)
		gSP.matrix.modelView[0][i][j] = 0.0f;

	gSP.matrix.modelView[0][0][0] = 1.0f;
	gSP.matrix.modelView[0][1][1] = 1.0f;
	gSP.matrix.modelView[0][2][2] = 1.0f;
	gSP.matrix.modelView[0][3][3] = 1.0f;

	gSP.clipRatio = 1U;

	gDP.otherMode._u64 = 0U;
	gDP.otherMode.bi_lerp0 = gDP.otherMode.bi_lerp1 = 1;
}

u32 DepthClearColor = 0xfffcfffc;

static
void setDepthClearColor()
{
	if (strstr(RSP.romname, (const char *)"Elmo's") != nullptr)
		DepthClearColor = 0xFFFFFFFF;
	else if (strstr(RSP.romname, (const char *)"Taz Express") != nullptr)
		DepthClearColor = 0xFFBCFFBC;
	else if (strstr(RSP.romname, (const char *)"NFL QBC 2000") != nullptr || strstr(RSP.romname, (const char *)"NFL Quarterback Club") != nullptr || strstr(RSP.romname, (const char *)"Jeremy McGrath Super") != nullptr)
		DepthClearColor = 0xFFFDFFFC;
	else
		DepthClearColor = 0xFFFCFFFC;
}

void RSP_Init()
{
	if (RDRAMSize == 0) {
#ifdef OS_WINDOWS
		// Calculate RDRAM size by intentionally causing an access violation
		u32 test;
		try
		{
			test = RDRAM[0x007FFFFF] + 1;
		}
		catch (...)
		{
			test = 0;
		}
		if (test > 0)
			RDRAMSize = 0x7FFFFF;
		else
			RDRAMSize = 0x3FFFFF;
#else // OS_WINDOWS
		RDRAMSize = 1024 * 1024 * 8 - 1;
#endif // OS_WINDOWS
	}

	RSP.uc_start = RSP.uc_dstart = 0;
	RSP.LLE = false;
	RSP.infloop = false;

	// get the name of the ROM
	char romname[21];
	for (int i = 0; i < 20; ++i)
		romname[i] = HEADER[(32 + i) ^ 3];
	romname[20] = 0;

	// remove all trailing spaces
	while (romname[strlen(romname) - 1] == ' ')
		romname[strlen(romname) - 1] = 0;

	if (strcmp(RSP.romname, romname) != 0)
		TFH.shutdown();

	strncpy(RSP.romname, romname, 21);
	setDepthClearColor();
	config.generalEmulation.hacks = 0;
	if (strstr(RSP.romname, (const char *)"OgreBattle64") != nullptr)
		config.generalEmulation.hacks |= hack_Ogre64;
	else if (strstr(RSP.romname, (const char *)"F1 POLE POSITION 64") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"ROADSTERS TROPHY") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"VIGILANTE 8") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"CONKER BFD") != nullptr)
		config.generalEmulation.hacks |= hack_blurPauseScreen | hack_rectDepthBufferCopyCBFD | hack_fbTextureOffset;
	else if (strstr(RSP.romname, (const char *)"MICKEY USA") != nullptr)
		config.generalEmulation.hacks |= hack_blurPauseScreen;
	else if (strstr(RSP.romname, (const char *)"GOLDENEYE") != nullptr)
		config.generalEmulation.hacks |= hack_clearAloneDepthBuffer;
	else if (strstr(RSP.romname, (const char *)"STARCRAFT 64") != nullptr)
		config.generalEmulation.hacks |= hack_StarCraftBackgrounds;
	else if (strstr(RSP.romname, (const char *)"THE LEGEND OF ZELDA") != nullptr ||
			 strstr(RSP.romname, (const char *)"ZELDA MASTER QUEST") != nullptr)
		config.generalEmulation.hacks |= hack_subscreen | hack_ZeldaMonochrome;
	else if (strstr(RSP.romname, (const char *)"DOUBUTSUNOMORI") != nullptr ||
			 strstr(RSP.romname, (const char *)"ANIMAL FOREST") != nullptr)
		config.generalEmulation.hacks |= hack_subscreen;
	else if (strstr(RSP.romname, (const char *)"Lode Runner 3D") != nullptr)
		config.generalEmulation.hacks |= hack_LodeRunner;
	else if (strstr(RSP.romname, (const char *)"Blast") != nullptr)
		config.generalEmulation.hacks |= hack_blastCorps;
	else if (strstr(RSP.romname, (const char *)"MASK") != nullptr) // Zelda MM
		config.generalEmulation.hacks |= hack_ZeldaMonochrome | hack_ZeldaMM;
	else if (strstr(RSP.romname, (const char *)"Perfect Dark") != nullptr ||
			 strstr(RSP.romname, (const char *)"PERFECT DARK") != nullptr)
		config.generalEmulation.hacks |= hack_rectDepthBufferCopyPD | hack_clearAloneDepthBuffer;
	else if (strstr(RSP.romname, (const char *)"Jeremy McGrath Super") != nullptr)
		config.generalEmulation.hacks |= hack_ModifyVertexXyInShader;
	else if (strstr(RSP.romname, (const char *)"RAT ATTACK") != nullptr)
		config.generalEmulation.hacks |= hack_ModifyVertexXyInShader;
	else if (strstr(RSP.romname, (const char *)"Quake") != nullptr)
		config.generalEmulation.hacks |= hack_doNotResetOtherModeH|hack_doNotResetOtherModeL;
	else if (strstr(RSP.romname, (const char *)"QUAKE II") != nullptr ||
			 strstr(RSP.romname, (const char *)"GAUNTLET LEGENDS") != nullptr)
		config.generalEmulation.hacks |= hack_doNotResetOtherModeH;
	else if (strstr(RSP.romname, (const char *)"quarterback_club_98") != nullptr)
		config.generalEmulation.hacks |= hack_LoadDepthTextures;
	else if (strstr(RSP.romname, (const char *)"WIN BACK") != nullptr ||
		strstr(RSP.romname, (const char *)"OPERATION WINBACK") != nullptr)
		config.generalEmulation.hacks |= hack_WinBack;
	else if (strstr(RSP.romname, (const char *)"POKEMON SNAP") != nullptr)
		config.generalEmulation.hacks |= hack_Snap;
	else if (strstr(RSP.romname, (const char *)"MARIOKART64") != nullptr)
		config.generalEmulation.hacks |= hack_MK64;
	else if (strstr(RSP.romname, (const char *)"Resident Evil II") ||
			 strstr(RSP.romname, (const char *)"BioHazard II"))
		config.generalEmulation.hacks |= hack_RE2 | hack_ModifyVertexXyInShader | hack_LoadDepthTextures;
	else if (strstr(RSP.romname, (const char *)"THPS") != nullptr)
		config.generalEmulation.hacks |= hack_TonyHawk;
	else if (strstr(RSP.romname, (const char *)"NITRO64") != nullptr)
		config.generalEmulation.hacks |= hack_WCWNitro;
	else if (strstr(RSP.romname, (const char *)"MarioTennis") != nullptr)
		config.generalEmulation.hacks |= hack_fbTextureOffset;
	else if (strstr(RSP.romname, (const char *)"Extreme G 2") != nullptr ||
		strstr(RSP.romname, (const char *)"\xb4\xb8\xbd\xc4\xd8\xb0\xd1\x47\x32") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"PAPER MARIO") ||
		strstr(RSP.romname, (const char *)"MARIO STORY"))
		config.generalEmulation.hacks |= hack_paper_mario_subscreen;

	api().FindPluginPath(RSP.pluginpath);

	RSP_SetDefaultState();
}
