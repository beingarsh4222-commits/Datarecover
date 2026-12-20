// Minimal xUnit-compatible API + console runner, used ONLY when the project is
// built with -p:OfflineXunitShim=true (no NuGet access). The normal build uses
// the real xunit packages and this folder is excluded.
using System.Collections;
using System.Diagnostics;
using System.Reflection;

namespace Xunit
{
    [AttributeUsage(AttributeTargets.Method)]
    public class FactAttribute : Attribute { public string? Skip { get; set; } }

    [AttributeUsage(AttributeTargets.Method)]
    public sealed class TheoryAttribute : FactAttribute { }

    [AttributeUsage(AttributeTargets.Method, AllowMultiple = true)]
    public sealed class InlineDataAttribute(params object?[] data) : Attribute { public object?[] Data { get; } = data; }

    public sealed class XunitException(string m) : Exception(m);

    public static class Assert
    {
        static void Fail(string m) => throw new XunitException(m);
        public static void True(bool c, string? m = null) { if (!c) Fail(m ?? "Assert.True() failed"); }
        public static void False(bool c, string? m = null) { if (c) Fail(m ?? "Assert.False() failed"); }
        public static void Equal<T>(T expected, T actual)
        {
            if (expected is IEnumerable e && actual is IEnumerable a && expected is not string)
            {
                if (!e.Cast<object?>().SequenceEqual(a.Cast<object?>())) Fail("Assert.Equal() failed: sequences differ");
                return;
            }
            if (!EqualityComparer<T>.Default.Equals(expected, actual)) Fail($"Assert.Equal() failed\n  Expected: {expected}\n  Actual:   {actual}");
        }
        public static void NotEqual<T>(T expected, T actual)
        {
            if (EqualityComparer<T>.Default.Equals(expected, actual)) Fail($"Assert.NotEqual() failed: {actual}");
        }
        public static void Null(object? o) { if (o is not null) Fail($"Assert.Null() failed: {o}"); }
        public static void NotNull(object? o) { if (o is null) Fail("Assert.NotNull() failed"); }
        public static void Empty(IEnumerable c) { if (c.Cast<object?>().Any()) Fail("Assert.Empty() failed"); }
        public static void NotEmpty(IEnumerable c) { if (!c.Cast<object?>().Any()) Fail("Assert.NotEmpty() failed"); }
        public static T Single<T>(IEnumerable<T> c) { var l = c.ToList(); if (l.Count != 1) Fail($"Assert.Single() failed: {l.Count} items"); return l[0]; }
        public static void Contains(string sub, string? s) { if (s is null || !s.Contains(sub)) Fail($"Assert.Contains() failed: '{sub}' not in '{s}'"); }
        public static void DoesNotContain(string sub, string? s) { if (s is not null && s.Contains(sub)) Fail($"Assert.DoesNotContain() failed: '{sub}' in '{s}'"); }
        public static void Contains<T>(T item, IEnumerable<T> c) { if (!c.Contains(item)) Fail($"Assert.Contains() failed: {item}"); }
        public static void Contains<T>(IEnumerable<T> c, Predicate<T> p) { if (!c.Any(x => p(x))) Fail("Assert.Contains() failed: no match"); }
        public static void DoesNotContain<T>(IEnumerable<T> c, Predicate<T> p) { if (c.Any(x => p(x))) Fail("Assert.DoesNotContain() failed: match found"); }
        public static void All<T>(IEnumerable<T> c, Action<T> a) { foreach (var x in c) a(x); }
        public static void StartsWith(string p, string? s) { if (s is null || !s.StartsWith(p)) Fail($"Assert.StartsWith() failed: '{s}'"); }
        public static void EndsWith(string p, string? s) { if (s is null || !s.EndsWith(p)) Fail($"Assert.EndsWith() failed: '{s}'"); }
        public static void InRange<T>(T v, T lo, T hi) where T : IComparable<T> { if (v.CompareTo(lo) < 0 || v.CompareTo(hi) > 0) Fail($"Assert.InRange() failed: {v}"); }
        public static T IsType<T>(object? o) { if (o is not T t || o.GetType() != typeof(T)) { Fail($"Assert.IsType() failed: {o?.GetType()}"); return default!; } return t; }
        public static T Throws<T>(Action a) where T : Exception
        {
            try { a(); }
            catch (Exception ex) when (ex.GetType() == typeof(T)) { return (T)ex; }
            catch (Exception ex) { Fail($"Assert.Throws() failed: expected {typeof(T).Name}, got {ex.GetType().Name}: {ex.Message}"); }
            Fail($"Assert.Throws() failed: no exception, expected {typeof(T).Name}");
            return null!;
        }
        public static T ThrowsAny<T>(Action a) where T : Exception
        {
            try { a(); }
            catch (T ex) { return ex; }
            catch (Exception ex) { Fail($"Assert.ThrowsAny() failed: got {ex.GetType().Name}"); }
            Fail("Assert.ThrowsAny() failed: no exception");
            return null!;
        }
        public static async Task<T> ThrowsAnyAsync<T>(Func<Task> a) where T : Exception
        {
            try { await a(); }
            catch (T ex) { return ex; }
            catch (Exception ex) { Fail($"Assert.ThrowsAnyAsync() failed: got {ex.GetType().Name}"); }
            Fail("Assert.ThrowsAnyAsync() failed: no exception");
            return null!;
        }
    }
}

namespace ArshRecovery.Tests.Shim
{
    public static class Runner
    {
        public static int Main(string[] args)
        {
            string? filter = args.FirstOrDefault();
            int pass = 0, fail = 0, skip = 0;
            var total = Stopwatch.StartNew();
            var types = typeof(Runner).Assembly.GetTypes().Where(t => t.IsClass && !t.IsAbstract && t.Namespace != typeof(Runner).Namespace)
                .OrderBy(t => t.FullName);
            foreach (var type in types)
            foreach (var m in type.GetMethods(BindingFlags.Public | BindingFlags.Instance).OrderBy(m => m.MetadataToken))
            {
                var fact = m.GetCustomAttribute<Xunit.FactAttribute>();
                if (fact is null) continue;
                string baseName = $"{type.Name}.{m.Name}";
                if (filter is not null && !baseName.Contains(filter, StringComparison.OrdinalIgnoreCase)) continue;
                var cases = m.GetCustomAttributes<Xunit.InlineDataAttribute>().Select(d => d.Data).ToList();
                if (cases.Count == 0) cases.Add([]);
                foreach (var data in cases)
                {
                    string name = data.Length == 0 ? baseName : $"{baseName}({string.Join(", ", data.Select(d => d ?? "null"))})";
                    if (fact.Skip is not null) { Console.WriteLine($"[SKIP] {name}: {fact.Skip}"); ++skip; continue; }
                    var sw = Stopwatch.StartNew();
                    object? inst = null;
                    try
                    {
                        inst = Activator.CreateInstance(type);
                        var r = m.Invoke(inst, data.Length == 0 ? null : data);
                        if (r is Task t) t.GetAwaiter().GetResult();
                        Console.WriteLine($"[PASS] {name} ({sw.ElapsedMilliseconds} ms)");
                        ++pass;
                    }
                    catch (Exception ex)
                    {
                        var e = ex is TargetInvocationException { InnerException: { } inner } ? inner : ex;
                        Console.WriteLine($"[FAIL] {name}\n       {e.GetType().Name}: {e.Message.Replace("\n", "\n       ")}\n{e.StackTrace}");
                        ++fail;
                    }
                    finally { (inst as IDisposable)?.Dispose(); }
                }
            }
            Console.WriteLine($"\nTotal: {pass + fail + skip}, Passed: {pass}, Failed: {fail}, Skipped: {skip}  ({total.Elapsed.TotalSeconds:0.0} s)");
            return fail == 0 ? 0 : 1;
        }
    }
}
