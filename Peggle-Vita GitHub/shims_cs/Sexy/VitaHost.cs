using System;
using System.IO;
using Microsoft.Xna.Framework;
using Microsoft.Xna.Framework.Graphics;

namespace Sexy;

// Vita replacement for PeggleClassic's GameActivity.OnCreate (Android host). Translated like game code, so it is type-checked against the
// real game classes. Everything platform-native goes through NativeHost, whose bodies are replaced by hand-written C++ (BodyOverrides in
// Cs2Cpp/Program.cs) that call platform/peggle_native.cpp.
public static class NativeHost
{
	public static uint[] DecodeImage(byte[] theData, out int theW, out int theH) { theW = 0; theH = 0; return null; }
	public static void NoteLoad(string thePath) { }
	public static float HoverVolume() { return 3.5f; }   // main menu hover sound (r44: 2.5 -> 3.5), times the file at the current effects volume (loader.cfg hover_volume)
	public static Texture2D LoadPacked(GraphicsDevice theDevice, string thePath, string theMask, uint theSalt) { return null; }   // saved compressed copy of a big sheet (peggle_texpack.cpp)
	public static Texture2D StorePacked(GraphicsDevice theDevice, string thePath, string theMask, uint theSalt, uint[] thePixels, int theW, int theH) { return null; }   // compress and save; null = upload as RGBA
	public static void FreeInts(int[] theInts) { }
	public static void FreePhysObjs(PhysObj[] thePhysObjs) { }   // per-update snapshot arrays (List.ToArray) are deleted right after their loop
	public static void FreeBalls(Ball[] theBalls) { }
	public static void FreeBytes(byte[] theBytes) { }
	public static void FreeFloats(float[] theFloats) { }
	public static void FreeTriVerts(TriVertex[] theVerts) { }   // a Brick's two TriVertex[30] draw buffers, freed when the board drops its objects
	public static void FreeBall(Ball theBall) { }   // a temporary look-ahead ball that was never added to the board
	public static void FreeCollisions(CollisionInfo[] theInfos) { }
	public static void FreeSyncIds(System.Collections.Generic.Dictionary<object, int> theDict) { }
	public static void FreeSyncObjs(System.Collections.Generic.Dictionary<int, object> theDict) { }
	public static void FreeDataReader(DataReader theReader) { }
	public static void FreeDataWriter(DataWriter theWriter) { }
	public static void FreeVec2List(System.Collections.Generic.List<SexyVector2> theList) { }
	public static void FreeTransform2D(SexyTransform2D theTransform) { }
	public static void FreeStringBuilder(System.Text.StringBuilder theBuilder) { }
	public static bool NextAfterPair(System.Collections.Generic.SortedSet<CollisionPair> theSet, CollisionPair theCur, out CollisionPair theNext) { theNext = default; return false; }   // binary search in the sorted vector
	public static void Premultiply(uint[] thePixels) { }   // native loops (peggle_native.cpp): the translated per-pixel C# is slow on the Vita
	public static void Unpremultiply(uint[] thePixels) { }
	public static void MergeAlpha(uint[] theColor, uint[] theAlpha) { }
	public static void ExtrudeEdges(uint[] thePixels, int theW, int theH, int[] theRects, int theCount) { }
	public static void ResizeBits(uint[] theSrc, int theSrcW, int theSrcH, uint[] theDst, int theDstW, int theDstH) { }   // native Catmull-Rom resize (peggle_native.cpp)
	public static bool ThreadedLoading() { return false; }   // true when the platform can run the resource loader on its own thread
	public static void WaitUploads() { }                      // loader thread: block until the main thread has uploaded every queued texture
	public static bool RightStickOff = false;   // Extra Options "Right Stick Off": the game ignores the right stick (stick drift); read by Board.cs and MenuNav.cs
	public static bool SkipResize(int theSrcW, int theSrcH, int theDstW, int theDstH) { return false; }   // r66 test switch (loader.cfg nights_resize=0): keep the Nights loading picture at file size
	public static Texture2D NewScaledTexture(GraphicsDevice theDevice, int theStoreW, int theStoreH, int theW, int theH) { return null; }   // pixels stored theStoreW x theStoreH, drawn as theW x theH
	public static void FreePixels(uint[] thePixels) { }   // no GC here: the decoded pixel array is deleted once it is uploaded
	public static bool GpuConfirm(int theMinPresents) { return true; }   // nothing waiting to be freed and no GL delete for this many presents (vita_gfx.cpp)
	public static int ConfirmPresents() { return 0; }   // loader.cfg confirm_presents (0 = no loading dialog)
	public static bool PromptStart(string theText) { return false; }
	public static int PromptPoll() { return 2; }
	public static string PromptText() { return null; }
	public static int MusicOpen(string thePath) { return -1; }
	public static void MusicPlay(int theId, bool theLoop) { }
	public static void MusicStop() { }
	public static void MusicPause() { }
	public static void MusicResume() { }
	public static void MusicSetVolume(float theVolume) { }
	public static bool MusicIsStopped() { return true; }
	public static void MusicClose(int theId) { }
}

public class NativeTrack
{
	public int Id;
}

public class NativeMusicPlayer : MusicPlayer
{
	public override object Open(string theFullPath)
	{
		int id = NativeHost.MusicOpen(theFullPath);
		if (id < 0)
		{
			return null;
		}
		NativeTrack t = new NativeTrack();
		t.Id = id;
		return t;
	}

	public override void Play(object theTrack, bool loop)
	{
		NativeTrack t = theTrack as NativeTrack;
		if (t != null)
		{
			NativeHost.MusicPlay(t.Id, loop);
		}
	}

	public override void Stop()
	{
		NativeHost.MusicStop();
	}

	public override void Pause()
	{
		NativeHost.MusicPause();
	}

	public override void Resume()
	{
		NativeHost.MusicResume();
	}

	public override void SetVolume(float theVolume)
	{
		NativeHost.MusicSetVolume(theVolume);
	}

	public override bool IsStopped()
	{
		return NativeHost.MusicIsStopped();
	}

	public override void Close(object theTrack)
	{
		NativeTrack t = theTrack as NativeTrack;
		if (t != null)
		{
			NativeHost.MusicClose(t.Id);
		}
	}
}

public static class PeggleHost
{
	private static Main sGame;

	private static Action<string> sPromptDone;

	// called from EditManager.UpdatePrompt each frame while a text field is being edited
	public static void PumpPrompt()
	{
		if (sPromptDone == null) { return; }
		int st = NativeHost.PromptPoll();
		if (st == 0) { return; }
		Action<string> d = sPromptDone;
		sPromptDone = null;
		d(st == 1 ? NativeHost.PromptText() : null);
	}

	// dataRoot = e.g. "ux0:data/peggle". The game's assets go in <dataRoot>/assets, saves in <dataRoot>/save, user level packs in <dataRoot>/levelpacks.
	public static void Run(string dataRoot)
	{
		ContentFS.Root = Path.Combine(dataRoot, "assets");
		string saveDir = Path.Combine(dataRoot, "save");
		Directory.CreateDirectory(saveDir);
		string packDir = Path.Combine(dataRoot, "levelpacks");
		Directory.CreateDirectory(packDir);
		CustomLevelPacks.sFolders.Add(packDir);
		ImageFileLoader.PlatformDecoder = new ImageFileLoader.Decoder(NativeHost.DecodeImage);
		StreamMusicInterface.PlatformPlayer = new NativeMusicPlayer();
		EditManager.TextPromptHandler = (string theText, Action<string> theDone) =>
		{
			if (NativeHost.PromptStart(theText)) { sPromptDone = theDone; }
			else { theDone(null); }
		};
		Main.NativeScreenSize = new Point(960, 544);
		Main.AppFactory = (Main game) => new ThunderballApp(game);
		Main.ExitHandler = () => { ((Game)sGame).Exit(); };
		Main.OpenUrlHandler = (string theUrl) => { };
		sGame = new Main();
		sGame.applicationStoragePath = saveDir;
		((Game)sGame).Run();
	}
}
