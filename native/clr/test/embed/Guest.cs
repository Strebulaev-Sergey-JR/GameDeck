using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

// What a game's own code looks like from the player's side: classes it finds by name, methods it
// calls, functions of its own that are called back.
// What a player makes by itself is known by this parent.
namespace UnityEngine { public class Object { } }
namespace Guest {
    public struct Vector { public float x, y, z; public Vector(float a, float b, float c) { x = a; y = b; z = c; } public override string ToString() { return x + "," + y + "," + z; } }
    public struct Large { public double a, b, c, d; }
    public struct Small { public int a; }

    [AttributeUsage(AttributeTargets.All)] public class MarkAttribute : Attribute { public string Text; public int Order; public MarkAttribute(string text) { Text = text; } }
    public class NativeError : Exception { public NativeError(string text) : base(text) { } }

    public static class Host {
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int Add(int a, int b);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern float Mix(float a, int b, double c, float d, long e, float f);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern bool IsLong(string text);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern string Shout(string text);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Move(ref Vector place, ref Vector by, out Vector result);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int Sum(int[] numbers);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Fill(object[] all, object with);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Fail(string text);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern object Again(object target, int depth);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern sbyte Tiny(sbyte value);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern IntPtr Function(int number);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int Use(IntPtr function, int times);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Collect();
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Swap(object[] all, uint seed, int length);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Say(string text);
    }

    public delegate int Callback(int number, float real, string text, ref Vector place);
    public delegate double Binary(double a, double b);
    public delegate Large Bigger(Large value, int by);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int Counter(int n);

    [Mark("the base", Order = 3)] public abstract class Behaviour : UnityEngine.Object {
        public string name = "none"; protected int updates; public static int alive; public Behaviour other;
        public Behaviour() { Interlocked.Increment(ref alive); }
        public virtual void Update(float time) { updates++; }
        public abstract int Kind { get; }
        public int Updates { get { return updates; } }
    }
    public class Player : Behaviour {
        [Mark("speed")] public float speed = 2; Vector place; public Vector Place { get { return place; } set { place = value; } }
        public List<string> things = new List<string> { "one", "two" }; public object loot;
        public static readonly Dictionary<string, Player> All = new Dictionary<string, Player>();
        public Player() { lock (All) All[name + All.Count] = this; }
        public override void Update(float time) { base.Update(time); place.x += speed * time; Vector by = new Vector(0, time, 0), to; Host.Move(ref place, ref by, out to); place = to; }
        public override int Kind { get { return 7; } }
        public string Describe(string word, int number, ref int back) { back = number * 2; return word + number + place + things.Count; }
        public Vector Turned(Vector around, float angle) { return new Vector(place.x + around.x * angle, place.y + around.y, around.z); }
        public void Break(int how) { if (how == 0) throw new NativeError("on purpose"); if (how == 1) { Player nobody = null; nobody.speed = 1; } if (how == 2) { int[] few = new int[2]; few[how] = 1; } if (how == 3) { int zero = how - 3; how /= zero; } }
        IEnumerator<int> Steps() { for (int i = 0; i < 3; i++) { speed += i; yield return i; } }
        public System.Collections.IEnumerator Start() { return Steps(); }
        public class Inner { public int deep = 5; }
    }
    public static class Tests {
        [DllImport("native")] static extern int plugin_add(int a, int b, int c, int d, int e, int f);
        [DllImport("native")] static extern double plugin_real(double a, float b, int c, double d, float e, double f);
        [DllImport("native")] static extern Large plugin_large(Large value, Small small, Vector place);
        [DllImport("native", CharSet = CharSet.Ansi)] static extern int plugin_text(string text, StringBuilder back, int room);
        [DllImport("native")] static extern int plugin_calls(Callback function, int times);
        [DllImport("native")] static extern int plugin_sort(int[] numbers, int count);

        static int OnCall(int number, float real, string text, ref Vector place) { place.x += number; return (int)(number * real) + text.Length; }
        public static string Calls() {
            var told = new StringBuilder(); Vector a = new Vector(1, 2, 3), b = new Vector(10, 20, 30), c;
            told.Append(Host.Add(3, 4)).Append(' ').Append(Host.Mix(1.5f, 2, 0.25, 4, 1L << 33, 0.5f)).Append(' ').Append(Host.IsLong("a rather long text")).Append(Host.IsLong("short")).Append(' ').Append(Host.Shout("loud"));
            Host.Move(ref a, ref b, out c); told.Append(' ').Append(c); told.Append(' ').Append(Host.Sum(new[] { 1, 2, 3, 4, 5 })); var all = new object[3]; Host.Fill(all, "x"); told.Append(' ').Append(string.Concat(all)); told.Append(' ').Append(Host.Tiny(-5));
            try { Host.Fail("from the host"); told.Append(" not reached"); } catch (NativeError e) { told.Append(' ').Append(e.Message); } finally { told.Append(" finally"); }
            return told.ToString();
        }
        public static string PluginNumbers() { return plugin_add(1, 2, 3, 4, 5, 6) + " " + plugin_real(1.5, 2.5f, 3, 4.5, 5.5f, 6.5); }
        public static string PluginStructs() { Large large = plugin_large(new Large { a = 1, b = 2, c = 3, d = 4 }, new Small { a = 5 }, new Vector(6, 7, 8)); return large.a + "/" + large.b + "/" + large.c + "/" + large.d; }
        public static string PluginTexts() { var back = new StringBuilder(64); return plugin_text("words", back, 64) + back.ToString(); }
        public static string PluginArrays() { int[] some = { 5, 3, 9, 1 }; plugin_sort(some, 4); return string.Join(",", some); }
        public static string PluginCallsBack() { return plugin_calls(OnCall, 3).ToString(); }
        public static string OursGivenOut() { Counter twice = n => n * 2; IntPtr pointer = Marshal.GetFunctionPointerForDelegate(twice); int sum = Host.Use(pointer, 5); GC.KeepAlive(twice); return sum.ToString(); }
        public static string TheirsAsDelegate() { return ((Binary)Marshal.GetDelegateForFunctionPointer(Host.Function(0), typeof(Binary)))(3, 4).ToString(); }
        public static string TheirsWithStructs() { return ((Bigger)Marshal.GetDelegateForFunctionPointer(Host.Function(1), typeof(Bigger)))(new Large { a = 1, b = 2, c = 3, d = 4 }, 2).d.ToString(); }
        [DllImport("native")] static extern int plugin_fails(int how);
        public static int Fail(int how) { return plugin_fails(how); }
        public static object Nested(object target, int depth) { if (depth == 0) throw new NativeError("deep"); try { return Host.Again(target, depth - 1); } catch (NativeError e) { return e.Message + depth; } }
        public static string Faults() {
            var told = new StringBuilder(); var player = new Player();
            for (int how = 0; how < 4; how++) try { player.Break(how); } catch (Exception e) { told.Append(e.GetType().Name).Append(' '); }
            int many = 0; for (int i = 0; i < 200; i++) try { player.Break(1); } catch (NullReferenceException) { many++; } return told.Append(many).ToString();
        }
        class Node { public Node Left, Right; public int[] Data = new int[8]; public int Value; }
        static Node Tree(int depth) { var node = new Node { Value = depth }; if (depth > 0) { node.Left = Tree(depth - 1); node.Right = Tree(depth - 1); } return node; }
        static int Count(Node node) { return node == null ? 0 : 1 + Count(node.Left) + Count(node.Right) + node.Data[3] + (node.Value < 0 ? 1000 : 0); }
        public static string Garbage(int threads) {
            int wrong = 0; var all = new Thread[threads];
            for (int t = 0; t < threads; t++) { all[t] = new Thread(() => { Node kept = Tree(10); for (int i = 0; i < 60; i++) { Node fresh = Tree(9); if (Count(fresh) != 1023) Interlocked.Increment(ref wrong); Node at = kept; for (int n = i; n != 0; n >>= 1) { if ((n & 1) != 0) { if (at.Left == null) break; at.Left = n == 1 ? Tree(at.Left.Value) : at.Left; at = at.Left; } else { if (at.Right == null) break; at = at.Right; } } if (Count(kept) != 2047) Interlocked.Increment(ref wrong); if (i % 20 == 0) Host.Collect(); } }); all[t].Start(); }
            foreach (var thread in all) thread.Join(); return wrong + " wrong";
        }
        // Whatever is taken for garbage by mistake is soon one of the nodes with a value below nothing.
        public static string Untold() {
            var all = new object[100000]; for (int n = 0; n < all.Length; n++) all[n] = new Node { Value = n };
            bool done = false; var collecting = new Thread(() => { while (!Volatile.Read(ref done)) Host.Collect(); }); collecting.Start();
            for (uint turn = 0; turn < 1500; turn++) { Host.Swap(all, turn, all.Length); for (int n = 0; n < 300; n++) new Node { Value = -1 }; }
            Volatile.Write(ref done, true); collecting.Join();
            var seen = new bool[all.Length]; int wrong = 0;
            foreach (Node node in all) if (node.Value < 0 || node.Data.Length != 8 || seen[node.Value]) wrong++; else seen[node.Value] = true;
            return wrong + " wrong";
        }
        public static string Library() {
            var words = new Dictionary<string, int>(); foreach (string word in "one two three two three three".Split(' ')) { int n; words.TryGetValue(word, out n); words[word] = n + 1; }
            return string.Join(";", words) + " " + 1234.5678.ToString("N2", System.Globalization.CultureInfo.InvariantCulture) + " " + new DateTime(2024, 2, 29).AddYears(1).ToString("yyyy-MM-dd") + " " + typeof(Player).GetProperty("Kind").GetValue(new Player(), null) + " " + Encoding.UTF8.GetByteCount("caf\u00e9") + " " + Environment.OSVersion.Platform;
        }
#if WINDOWS
        // This program started once more, which then only says a word, and what Windows knows of the two.
        public static string OtherPrograms(string path) {
            var told = new StringBuilder();
            using (var own = System.Diagnostics.Process.GetCurrentProcess()) told.Append(own.ProcessName.ToLowerInvariant()).Append(own.Modules.Count > 3).Append(own.WorkingSet64 > 1 << 20).Append(own.Threads != null);
            var with = new System.Diagnostics.ProcessStartInfo(path, "say \"a b\"") { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardInput = true };
            with.EnvironmentVariables["CLR_GUEST"] = "there";
            using (var other = System.Diagnostics.Process.Start(with)) {
                other.StandardInput.WriteLine("and back");
                other.StandardInput.Close();
                told.Append(' ').Append(other.StandardOutput.ReadToEnd().Trim()).Append(' ').Append(other.WaitForExit(20000)).Append(other.ExitCode);
            }
            try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("there is none.exe") { UseShellExecute = false }); } catch (System.ComponentModel.Win32Exception e) { told.Append(' ').Append(e.NativeErrorCode); }
            return told.ToString();
        }
#endif
        // Another thread and this one speak over a connection, and a reader is let go when it is closed.
        public static string Connection() {
            var listener = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0); listener.Start();
            var client = new System.Net.Sockets.TcpClient(); var connecting = client.ConnectAsync(System.Net.IPAddress.Loopback, ((System.Net.IPEndPoint)listener.LocalEndpoint).Port);
            var server = listener.AcceptTcpClient(); connecting.Wait(); listener.Stop();
            var room = new byte[16]; var reading = client.GetStream().ReadAsync(room, 0, 16); server.GetStream().Write(new byte[] { 104, 105 }, 0, 2);
            string how = Encoding.ASCII.GetString(room, 0, reading.Result);
            var waits = new Thread(() => { try { server.Client.Receive(new byte[1]); how += " came back"; } catch (Exception) { how += " let go"; } });
            waits.Start(); Thread.Sleep(200); server.Client.Close(); bool ended = waits.Join(10000); client.Close();
            return how + " " + ended + " " + System.Net.Dns.GetHostAddresses("127.0.0.1")[0];
        }
    }
    public static class Entry { static void Main(string[] all) { } }
}
