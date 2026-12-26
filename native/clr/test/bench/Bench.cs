// What games do all the time, a piece of each kind: how long its first turn takes, and a later one
// once it has run for a while. Then frames that leave garbage behind, for the longest of them.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text;
using System.Threading;

public struct Vector {
    public float x, y, z;
    public Vector(float x, float y, float z) { this.x = x; this.y = y; this.z = z; }
    public static Vector operator +(Vector a, Vector b) { return new Vector(a.x + b.x, a.y + b.y, a.z + b.z); }
    public static Vector operator -(Vector a, Vector b) { return new Vector(a.x - b.x, a.y - b.y, a.z - b.z); }
    public static Vector operator *(Vector a, float by) { return new Vector(a.x * by, a.y * by, a.z * by); }
    public static float Dot(Vector a, Vector b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    public static Vector Cross(Vector a, Vector b) { return new Vector(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
    public float Length { get { return (float)Math.Sqrt(Dot(this, this)); } }
}

public static class Player {
    [MethodImpl(MethodImplOptions.InternalCall)] public static extern int Add(int a, int b);
    [MethodImpl(MethodImplOptions.InternalCall)] public static extern void GetPosition(IntPtr of, out Vector position);
    [MethodImpl(MethodImplOptions.InternalCall)] public static extern void SetPosition(IntPtr of, ref Vector position);
    [MethodImpl(MethodImplOptions.InternalCall)] public static extern int Name(IntPtr of, string name);
    [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Update(object[] all, int times);
    [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Say(string line);
}

public interface IMoves { void Move(float time); }
public abstract class Thing : IMoves {
    public Vector Position, Speed;
    public int Updates;
    public abstract float Weight { get; }
    public virtual void Move(float time) { Position += Speed * time; }
    public void Update() { Updates++; Position.x += 0.5f; }
}
public class Ball : Thing { public override float Weight { get { return 2; } } }
public class Leaf : Thing {
    public override float Weight { get { return 0.1f; } }
    public override void Move(float time) { base.Move(time); Speed = Speed * 0.99f; }
}
public class Rock : Thing { public override float Weight { get { return 90; } } public override void Move(float time) { Position.y -= time; } }

public static class Bench {
    static readonly Thing[] things = Enumerable.Range(0, 2000).Select(n => n % 3 == 0 ? new Ball() : n % 3 == 1 ? (Thing)new Leaf { Speed = new Vector(1, 2, 3) } : new Rock()).ToArray();
    static readonly IntPtr place = new IntPtr(1);

    static int Vectors() {
        Vector at = new Vector(1, 2, 3), speed = new Vector(0.5f, 0.25f, 0.125f);
        float sum = 0;
        for (int n = 0; n < 40000; n++) {
            at += speed * 0.01f;
            Vector side = Vector.Cross(at, speed);
            if (side.Length > 1) sum += Vector.Dot(side, at - speed);
            speed = speed * 0.9999f;
        }
        return (int)(sum * 10) + (int)(at.x * 1000);
    }
    static int Virtual() {
        float weight = 0;
        for (int turn = 0; turn < 10; turn++) foreach (Thing thing in things) { thing.Move(0.01f); weight += thing.Weight; }
        return (int)weight;
    }
    static int Interfaces() {
        int count = 0;
        for (int turn = 0; turn < 10; turn++) foreach (Thing thing in things) { IMoves moves = thing; moves.Move(0.01f); if (moves is Leaf) count++; }
        return count;
    }
    static int Numbers() {
        uint state = 2463534242;
        int found = 0;
        for (int n = 0; n < 200000; n++) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; if (state % 7 == 3) found++; }
        return found;
    }
    static readonly float[] grid = new float[128 * 128];
    static int Arrays() {
        for (int turn = 0; turn < 4; turn++) for (int y = 1; y < 127; y++) for (int x = 1; x < 127; x++) grid[y * 128 + x] = (grid[y * 128 + x - 1] + grid[y * 128 + x + 1] + grid[(y - 1) * 128 + x] + grid[(y + 1) * 128 + x]) * 0.25f + (x == 64 && y == 64 ? 1 : 0);
        return grid[64 * 128 + 64] > 0 ? 1 : 0;
    }
    static int Collections() {
        var all = new Dictionary<int, int>();
        var list = new List<Vector>();
        for (int n = 0; n < 5000; n++) { all[n * 7919 % 10007] = n; list.Add(new Vector(n, 0, 1)); }
        int sum = 0;
        for (int n = 0; n < 10007; n++) { int value; if (all.TryGetValue(n, out value)) sum += value; }
        foreach (Vector one in list) sum += (int)one.x;
        for (int n = list.Count - 1; n >= 0; n -= 2) list.RemoveAt(list.Count - 1);
        return sum + list.Count;
    }
    static int Texts() {
        var text = new StringBuilder();
        for (int n = 0; n < 1000; n++) text.Append("score ").Append(n).Append(' ').Append((n * 0.5f).ToString("F1")).Append('\n');
        string[] lines = text.ToString().Split('\n');
        int sum = 0;
        foreach (string line in lines) { if (line.StartsWith("score 9", StringComparison.Ordinal)) sum += line.Length; sum += line.GetHashCode() == 0 ? 1 : 0; }
        return sum + string.Format("{0}/{1}", sum, lines.Length).Length;
    }
    static int Sorting() {
        var random = new Random(5);
        var all = new int[5000];
        for (int n = 0; n < all.Length; n++) all[n] = random.Next();
        Array.Sort(all);
        var other = things.ToList();
        other.Sort((a, b) => a.Weight.CompareTo(b.Weight));
        return all[2500] ^ other.Count;
    }
    static int Queries() { return things.Where(thing => thing.Weight > 1).Select(thing => thing.Weight).OrderBy(weight => weight).Take(500).Sum(weight => (int)weight) + things.Any(thing => thing is Rock).GetHashCode(); }
    static IEnumerator<int> Routine(int steps) { for (int n = 0; n < steps; n++) yield return n; }
    static int Routines() {
        int sum = 0;
        for (int n = 0; n < 300; n++) { IEnumerator<int> one = Routine(50); while (one.MoveNext()) sum += one.Current; }
        return sum;
    }
    static event Action<int> happened;
    static int counted;
    static int Events() {
        if (happened == null) { happened += n => counted += n; happened += n => counted ^= n; }
        for (int n = 0; n < 30000; n++) happened(n);
        return 0;
    }
    class Item { public Item Next; public int Number; public object Boxed; }
    static int Objects() {
        Item first = null;
        for (int n = 0; n < 20000; n++) first = new Item { Next = n % 100 == 0 ? null : first, Number = n, Boxed = n };
        int sum = 0;
        for (Item at = first; at != null; at = at.Next) sum += at.Number + (int)at.Boxed;
        return sum;
    }
    static int Failures() {
        int caught = 0;
        for (int n = 0; n < 200; n++) try { if (n % 2 == 0) throw new InvalidOperationException(); object none = null; none.ToString(); } catch (InvalidOperationException) { caught++; } catch (NullReferenceException) { caught += 2; }
        return caught;
    }
    static int ToPlayer() {
        int sum = 0;
        for (int n = 0; n < 5000; n++) sum = Player.Add(sum, n);
        for (int n = 0; n < 5000; n++) { Vector at; Player.GetPosition(place, out at); at.x += 1; Player.SetPosition(place, ref at); }
        for (int n = 0; n < 1000; n++) sum += Player.Name(place, "a name");
        return sum;
    }
    static int FromPlayer() { Player.Update(things, 2); return things.Length; }

    static double Median(List<double> all) { var sorted = all.ToArray(); Array.Sort(sorted); return sorted[sorted.Length / 2]; }
    static double Now() { return Stopwatch.GetTimestamp() * 1000.0 / Stopwatch.Frequency; }

    static void Measure(string name, Func<int> run) {
        double begun = Now();
        int result = run();
        double first = Now() - begun;
        var turns = new List<double>();
        while (Now() - begun < 1500 || turns.Count < 10) { double start = Now(); run(); turns.Add(Now() - start); }
        turns.RemoveRange(0, turns.Count / 2);
        Player.Say(string.Format("turn {0} {1:F3} {2:F4} {3}", name, first, Median(turns), result));
    }

    // A level in memory, and frames that each leave a few hundred KB behind and change some of it. The
    // large one is what a big game holds: how long a pause gets depends on that. A game does this only
    // as often as there are pictures, one in so many milliseconds; at full speed it is far more garbage.
    public static void Frames(string kind, int size, int turns, int each) {
        var level = new List<Item>();
        for (int n = 0; n < size; n++) { Item chain = null; for (int k = 0; k < 60; k++) chain = new Item { Next = chain, Number = k, Boxed = k % 4 == 0 ? new int[8] : null }; level.Add(chain); }
        var frames = new List<double>(4000);
        var random = new Random(3);
        int before = GC.CollectionCount(0);
        double begun = Now();
        for (int frame = 0; frame < turns; frame++) {
            double start = Now();
            for (int n = 0; n < 3000; n++) { var item = new Item { Boxed = n }; if (n % 100 == 0) { item.Next = level[random.Next(level.Count)].Next; level[random.Next(level.Count)].Next = item; } }
            var text = new StringBuilder();
            for (int n = 0; n < 60; n++) text.Append("line ").Append(n);
            var room = new byte[64 << 10];
            room[frame % room.Length] = (byte)text.Length;
            frames.Add(Now() - start);
            if (each > 0) Thread.Sleep(Math.Max(0, each - (int)(Now() - start)));
        }
        double whole = Now() - begun;
        double usual = Median(frames);
        int worst = frames.IndexOf(frames.Max());
        long held = GC.GetTotalMemory(false) >> 20;
        frames.Sort();
        Player.Say(string.Format(kind + " {0:F3} {1:F3} {2:F3} {3:F3} {4} {5:F0} {6} {7}", usual, frames[frames.Count * 99 / 100], frames[frames.Count * 999 / 1000], frames[frames.Count - 1], GC.CollectionCount(0) - before, whole, held, worst));
    }

    public static void Run() {
        Measure("vectors", Vectors);
        Measure("virtual", Virtual);
        Measure("interfaces", Interfaces);
        Measure("numbers", Numbers);
        Measure("arrays", Arrays);
        Measure("collections", Collections);
        Measure("texts", Texts);
        Measure("sorting", Sorting);
        Measure("queries", Queries);
        Measure("routines", Routines);
        Measure("events", Events);
        Measure("objects", Objects);
        Measure("failures", Failures);
        Measure("to-player", ToPlayer);
        Measure("from-player", FromPlayer);
        Frames("frames", 6000, 3000, 0);
        Frames("large", 60000, 3000, 0);
    }
}

// Only the large level: the most memory that this takes is not hidden behind what the others took.
public static class Level { public static void Run() { Bench.Frames("large", 60000, 3000, 0); Bench.Frames("paced", 60000, 1500, 11); } }

// The program ends in the middle of making garbage, on two threads. How long it goes on differs.
public static class Leave {
    static object[] kept = new object[50000];
    static void Make(int milliseconds) {
        Stopwatch watch = Stopwatch.StartNew();
        for (int n = 0; milliseconds < 0 || watch.ElapsedMilliseconds < milliseconds; n++) kept[n % kept.Length] = new byte[200 + n % 1000];
    }
    public static void Run() {
        Thread beside = new Thread(() => Make(-1));
        beside.IsBackground = true;
        beside.Start();
        Make(300 + (Environment.TickCount & 511));
    }
}
