#include "check.h"

#include <algorithm>
#include <deque>
#include <set>
#include <unordered_set>

#include "files.h"
#include "icalls.h"
#include "program.h"
#include "reflection.h"
#include "store.h"

namespace clr {

namespace {

// A type with parameters is looked at with objects in their place, or with numbers where only a
// value will do.
std::vector<Type*> anything(const Span<Type*>& parameters) {
    std::vector<Type*> all;
    for (Type* const parameter : parameters) all.push_back(parameter->cls->constraintFlags & 8 ? &known.i4->type : &known.object->type);
    return all;
}

// Every method that has something to compile, or is a function of the engine.
template <class F> void eachMethod(Assembly* assembly, std::vector<std::string>& failed, F each) {
    Image* const image = assembly->image;
    for (u32 row = 1; row <= image->rows[TYPE_DEF]; row++) {
        Class* cls = classFromDefinition(image, row);
        if (!cls) { failed.push_back(std::string("a type: ") + missing()); continue; }
        if (cls->arguments) cls = instantiate(cls, anything(cls->arguments));
        if (!cls || !needMethods(cls)) { failed.push_back(std::string("a type: ") + (cls && cls->failure ? cls->failure : missing())); continue; }
        for (Method* method : cls->methods) {
            if (method->isAbstract() || (!method->rva && !method->isPInvoke() && !method->isInternal())) continue;
            if (method->arguments) method = instantiate(method, anything(method->arguments));
            if (method) each(method);
            else failed.push_back(std::string("a method: ") + missing());
        }
    }
}

// Types a program has to name, or to derive from, before any object of it can live in another
// program, domain or context. What only carries a message or a value along does not lead there.
bool leadsElsewhere(const Class* cls) {
    if (cls->image != known.object->image) return false;
    if (same(cls->name, "ContextBoundObject")) return true;
    if (!startsWith(cls->space, "System.Runtime.Remoting")) return false;
    for (const char* const one : {"AsyncResult", "CallContext", "LogicalCallContext", "IllogicalCallContext", "ILogicalThreadAffinative", "RemotingServices"}) if (same(cls->name, one)) return false;
    return true;
}
bool leadsElsewhere(const Method* method) {
    if (method->cls->image != known.object->image) return false;
    // Whether an object is a stand-in is asked everywhere.
    if (same(method->cls->name, "RemotingServices")) return !same(method->name, "IsTransparentProxy") && !same(method->name, "IsObjectOutOfAppDomain");
    if (same(method->cls->name, "Marshal")) return same(method->name, "GetObjectForIUnknown") || same(method->name, "GetTypedObjectForIUnknown") || same(method->name, "CreateWrapperOfType");
    return leadsElsewhere(method->cls);
}

// Functions of the class library for objects of COM, which come about by way of one of them, or of a
// type a program declares to be such a one.
bool isCom(const Method* method) {
    if (method->cls->image != known.object->image) return false;
    if (same(method->cls->name, "__ComObject") || same(method->cls->space, "Mono.Interop")) return true;
    if (same(method->cls->name, "Type")) return startsWith(method->name, "GetTypeFromCLSID") || startsWith(method->name, "GetTypeFromProgID");
    if (!same(method->cls->name, "Marshal") || same(method->name, "IsComObject")) return false;
    for (const char* const part : {"IUnknown", "IDispatch", "ComObject", "ComInterface", "CCW", "NativeVariant", "AddRef", "Release", "QueryInterface", "BindToMoniker", "GetActiveObject"}) if (strstr(method->name, part)) return true;
    return false;
}

// What is only there where games run.
bool isForWindows(const Method* method) {
    return same(method->cls->name, "CurrentSystemTimeZone") || same(method->cls->space, "Microsoft.Win32") || (same(method->cls->space, "System.Diagnostics") && same(method->cls->name, "Process"));
}

// Types that are chosen for others, told apart only as far as compiled code differs by them: one
// reference is like any other. What can be said of a method with one choice holds for all like it.
class Shapes {
public:
    Class* of(Class* cls) {
        if (!cls->definition && !cls->isArray()) return cls;
        const auto known = classes_.find(cls);
        if (known != classes_.end()) return known->second;
        Class* made = cls;
        if (cls->definition) made = instantiate(cls->definition, all(cls->arguments));
        else if (cls->type.el == El::SzArray) made = arrayOf(argument(&cls->element->type)->cls);
        if (!made) made = cls;
        classes_.emplace(cls, made);
        return made;
    }
    Method* of(Method* method) {
        if (!method->cls->definition && !method->arguments) return method;
        Method* const plain = genericDefinitionOf(method);
        Method* const there = methodIn(of(method->cls), plain->definition ? plain->definition : plain);
        Method* const made = method->arguments && there ? instantiate(there, all(method->arguments)) : there;
        return made ? made : method;
    }

private:
    std::unordered_map<Class*, Class*> classes_;
    Type* argument(Type* type) { return isReference(type) ? &known.object->type : type->byref ? type : &of(type->cls)->type; }
    std::vector<Type*> all(const Span<Type*>& arguments) {
        std::vector<Type*> out;
        for (Type* const one : arguments) out.push_back(argument(one));
        return out;
    }
};

// Compiles a game in two rounds. What the player can start and all that this gets to is compiled the
// way it will run, with each choice of types. Everything else in the game is compiled as well, since
// a game may get there in ways nobody can see from outside, but once for all choices that are alike:
// the verdict needs no more than that.
class Preparation {
public:
    StoreWriter store;
    explicit Preparation(const char* path) : store(path) {}
    std::vector<std::string> failed, absent, spared;
    u32 methods = 0;
    // Whatever else is on the phone must not have to go for this.
    const u64 room = sys::freeMemory() / 2;
    bool tooLarge = false;

    // The player gets to this one.
    void reach(Method* method, Method* cause) {
        if (!fit(method, cause)) return;
        Met& met = met_.try_emplace(method, Met{cause}).first->second;
        if (met.reached) return;
        met.reached = met.looked = true;
        first_.push_back(method);
    }
    void look(Method* method, Method* cause) {
        if (!fit(method, cause)) return;
        method = shapes_.of(method);
        Met& met = met_.try_emplace(method, Met{cause}).first->second;
        if (met.looked) return;
        met.looked = true;
        second_.push_back(method);
    }
    void run(bool all) {
        while (!tooLarge && (!first_.empty() || (all && !second_.empty()))) {
            if (methods % 256 == 0) tooLarge = room && sys::mostMemory() > room;
            const bool exact = !first_.empty();
            std::deque<Method*>& from = exact ? first_ : second_;
            Method* const method = from.front();
            from.pop_front();
            Needs needs;
            std::string why;
            // With types chosen for the verdict alone, the code would hardly ever be of use.
            const bool keeps = exact || (!method->cls->definition && !method->arguments);
            if (!prepare(method, keeps ? &store : nullptr, needs, &why)) { failed.push_back(why + chain(method)); continue; }
            methods++;
            follow(method, needs, exact);
        }
    }

    // A class of the game may only ever be made by its name, so that no code tells of it.
    void look(Class* cls) {
        if (!seen_.insert(cls).second) return;
        use(shapes_.of(cls), !(cls->flags & flag::ABSTRACT_TYPE), nullptr);
        if (cls->flags & flag::IMPORT && com_.size() < 8) com_.push_back(nameOf(cls));
        for (const Class* one = cls->parent; one; one = one->parent) if (leadsElsewhere(one)) elsewhere(nameOf(one), cls->methods.count ? cls->methods[0] : nullptr);
    }
    // A function we lack does not count when what it works on cannot come about in this game. That is
    // looked at anew for each game. Should one get there all the same, the engine tells (unserved).
    void judge() {
        for (Method* const method : lacking_) {
            const char* const space = method->cls->image == known.object->image ? method->cls->space : "";
            const std::string name = nameOf(method, true);
            if (startsWith(space, "System.Runtime.Remoting") && elsewhere_.empty()) {
                spared.push_back(name + ": all objects live in the game itself, as nothing outside of mscorlib asks for anything else");
            } else if (same(space, "System.Reflection.Emit") && endsWith(method->cls->name, "Builder") && !made(KNOWN("System.Reflection.Emit", "AssemblyBuilder"))) {
                spared.push_back(name + ": types are put together in an assembly of their own, and nothing makes one");
            } else if (startsWith(method->cls->space, "System.Net.NetworkInformation") && (startsWith(method->cls->name, "MacOs") || startsWith(method->cls->name, "Aix"))) {
                spared.push_back(name + ": is for another system, and the library asks on which it is before it gets there");
            } else if (strstr(method->name, "unitydroid")) {
                spared.push_back(name + ": is for Android's own programs, and this is one for Windows");
            } else if (!sys::WINDOWS && isLibrary(method->cls->image) && isForWindows(method)) {
                spared.push_back(name + ": no game runs here, only tests do");
            } else if (isCom(method) && com_.empty()) {
                spared.push_back(name + ": is for objects of COM, and nothing in the game declares one or asks for one");
            } else {
                absent.push_back(name + chain(met_[method].cause));
            }
        }
        if (!lacking_.empty()) for (const std::string& one : com_) absent.push_back("objects of COM, by " + one);
        if (!lacking_.empty()) for (const std::string& one : elsewhere_) absent.push_back("objects that live elsewhere, by " + one);
    }

private:
    Shapes shapes_;
    std::vector<Method*> lacking_;
    std::vector<std::string> elsewhere_, com_;
    std::deque<Method*> first_, second_;
    struct Met { Method* cause; bool reached = false, looked = false; };
    std::unordered_map<Method*, Met> met_;
    std::unordered_map<Class*, bool> used_;                           // and whether there are objects of it
    std::unordered_set<Class*> seen_, named_;
    // For the first round: which objects there are, and what they are asked for. Under each class and
    // interface is what belongs to it; an interface with chosen types stands for all of its choices.
    std::unordered_set<Class*> made_;
    std::unordered_set<Method*> asked_;
    struct Under { std::vector<Class*> objects; std::vector<Method*> asked; };
    std::unordered_map<Class*, Under> under_;

    bool fit(Method* method, Method* cause) {
        if (!method || method->special == Special::Synthetic || method->isAbstract() || containsOpen(&method->cls->type) || method->isGenericDefinition()) return false;
        if (!method->isInternal()) return true;
        if (!isLibrary(method->cls->image)) return sys::WINDOWS;      // calls to the player look different elsewhere
        if (met_.try_emplace(method, Met{cause}).second && !hasInternal(method)) lacking_.push_back(method);
        return false;
    }

    void follow(Method* method, const Needs& needs, bool exact) {
        const bool outside = method->cls->image != known.object->image, own = !isLibrary(method->cls->image);
        // The library tries these two, and goes on without them.
        if (!isCom(method) && !endsWith(method->name, "ErrorInfo")) for (Class* const refused : needs.refused) absent.push_back(nameOf(refused) + ", handed to native code" + chain(method));
        for (const Fix& fix : needs.fixes) {
            if (fix.how == Fix::Low) continue;                        // the other half of the same
            switch (fix.kind) {
                case SymKind::Entry: case SymKind::MethodPtr: {
                    auto* const called = static_cast<Method*>(fix.of);
                    if (outside && leadsElsewhere(called)) elsewhere(nameOf(called), method);
                    if (own && isCom(called) && com_.size() < 8) com_.push_back(nameOf(called) + chain(method));
                    if (exact) {
                        reach(called, method);
                        if (fix.kind == SymKind::MethodPtr && called->isVirtual()) ask(called, method);
                    }
                    look(called, method);
                    break;
                }
                case SymKind::Table: case SymKind::Statics: case SymKind::ClassPtr: {
                    auto* used = static_cast<Class*>(fix.of);
                    if (outside && leadsElsewhere(used)) elsewhere(nameOf(used), method);
                    // Arrays and what is in a Nullable are made by functions that are told the class.
                    const bool makes = fix.kind == SymKind::Table || used->isArray() || used->nullable;
                    if (used->nullable) used = used->arguments[0]->cls;
                    bring(used, makes, method, exact);
                    if (Class* const comparer = comparerFor(used)) {
                        if (exact) reach(findMethod(comparer, ".ctor", 0, false), method);
                        look(findMethod(comparer, ".ctor", 0, false), method);
                        bring(comparer, true, method, exact);
                    }
                    break;
                }
                case SymKind::TypePtr:
                    if (!fix.plus) name(static_cast<Class*>(fix.of), method, exact);
                    break;
                case SymKind::Text: {
                    // Or the name of a type is there in letters. The class library has tables of such
                    // names, from which one is taken by a name that comes from outside. Of those only
                    // the ciphers count, which are usually made that way. Whatever else a game gets
                    // that way and lacks, it finds out while it runs, and the verdict is taken back.
                    const Image* const image = static_cast<Image*>(fix.of);
                    const Blob letters = image->userString(u32(fix.plus));
                    std::u16string chars(letters.size / 2, 0);
                    memcpy(chars.data(), letters.data, chars.size() * 2);
                    const std::string text = toUtf8(chars.data(), chars.size());
                    if (text.find('.') == std::string::npos || text.size() > 400 || strpbrk(text.c_str(), "/\\{}<>:;!?%")) break;
                    Type* const type = typeByName(text, image->assembly, false);
                    if (type && (own || same(type->cls->space, "System.Security.Cryptography"))) name(type->cls, method, exact);
                    break;
                }
                default: break;
            }
        }
        for (Class* const held : needs.held) name(held, method, exact);
        if (exact) for (Method* const asked : needs.asked) ask(asked, method);
    }

    // Whoever has the type of a class may make objects of it, without any code that says so. One
    // that has neither a constructor for everybody nor one without arguments is not made that way,
    // and the arguments of a call that takes any number of them never are.
    void name(Class* cls, Method* cause, bool exact) {
        if (cls->isArray() || same(cls->name, "ArgIterator") || cls->isInterface() || cls->flags & flag::ABSTRACT_TYPE || containsOpen(&cls->type) || cls == known.string || subclassOf(cls, known.delegate) || !needMethods(cls)) return;
        if (!named_.insert(cls).second && !exact) return;
        bool can = cls->valueType;
        for (Method* const method : cls->methods) {
            if (method->isStatic() || !same(method->name, ".ctor")) continue;
            const bool plain = method->signature() && !method->signature()->params.count;
            if (!plain && (method->flags & flag::ACCESS_MASK) != flag::PUBLIC) continue;
            can = true;
            if (exact && (plain || subclassOf(cls, known.attribute))) reach(method, cause);
            look(method, cause);
        }
        if (can) bring(cls, true, cause, exact);
    }
    void bring(Class* cls, bool made, Method* cause, bool exact) {
        if (exact) arrive(cls, made, cause);
        use(shapes_.of(cls), made, cause);
    }
    // The library makes what compares values of a type by reflection, so that no code names it.
    static Class* comparerFor(Class* cls) {
        if (!cls->definition || cls->image != known.object->image || !same(cls->space, "System.Collections.Generic") || containsOpen(&cls->type)) return nullptr;
        const bool equal = same(cls->name, "EqualityComparer`1");
        if (!equal && !same(cls->name, "Comparer`1")) return nullptr;
        Type* const of = cls->arguments[0];
        if (of->cls->nullable || of->cls->enumType) return nullptr;
        Class* const compares = instantiate(findKnown("System", equal ? "IEquatable`1" : "IComparable`1"), {of});
        const bool itself = compares && needTable(of->cls) && implements(of->cls, compares);
        Class* const general = findKnown("System.Collections.Generic", equal ? (itself ? "GenericEqualityComparer`1" : "ObjectEqualityComparer`1") : itself ? "GenericComparer`1" : "ObjectComparer`1");
        return general ? instantiate(general, {of}) : nullptr;
    }

    // Objects of a class can be asked for all of its virtual methods.
    void use(Class* cls, bool made, Method* cause) {
        if (containsOpen(&cls->type)) return;
        const auto [used, first] = used_.try_emplace(cls, made);
        if (!first && (used->second || !made)) return;
        used->second = made;
        if (!needTable(cls)) return;
        look(cls->cctor, cause);
        if (!made) return;
        look(cls->finalizer, cause);
        for (Method* const method : cls->slots) look(method, cause);
    }

    // In the first round only what somebody asks for is followed.
    void arrive(Class* cls, bool made, Method* cause) {
        if (containsOpen(&cls->type) || !needTable(cls)) return;
        reach(cls->cctor, cause);
        if (!made || !made_.insert(cls).second) return;
        reach(cls->finalizer, cause);
        const auto join = [&](Class* above) {
            Under& under = under_[kind(above)];
            under.objects.push_back(cls);
            for (Method* const asked : under.asked) answer(cls, above, asked, cause);
        };
        for (Class* const above : cls->supers) join(above);
        eachInterface(cls, join);
    }
    template <class F> static void eachInterface(Class* cls, F each) {
        for (Class* const one : cls->interfaces) each(one);
        if (cls->type.el != El::SzArray) return;
        // Those an array has for the kind of its items are not written down with it.
        for (const char* const name : {"IEnumerable`1", "ICollection`1", "IList`1", "IReadOnlyCollection`1", "IReadOnlyList`1"}) each(instantiate(findKnown("System.Collections.Generic", name), {&cls->element->type}));
    }
    static Class* kind(Class* above) { return above->isInterface() && above->definition ? above->definition : above; }
    void ask(Method* method, Method* cause) {
        Class* const above = method->cls;
        // One with types of its own is taken as it is.
        Method* const asked = above->isInterface() && method->definition && !method->arguments ? method->definition : method;
        if (!asked_.insert(asked).second) return;
        Under& under = under_[kind(above)];
        under.asked.push_back(asked);
        for (Class* const cls : under.objects) {
            if (!above->isInterface() || !above->definition) { answer(cls, above, asked, cause); continue; }
            eachInterface(cls, [&](Class* one) { if (one->definition == above->definition) answer(cls, one, asked, cause); });
        }
    }
    void answer(Class* cls, Class* above, Method* asked, Method* cause) { reach(findTarget(cls, asked->arguments ? asked : methodIn(above, asked)), cause); }

    void elsewhere(const std::string& by, Method* from) { if (elsewhere_.size() < 8) elsewhere_.push_back(by + chain(from)); }
    bool made(Class* cls) const {
        for (const auto& [used, whole] : used_) if (whole && (used == cls || subclassOf(used, cls))) return true;
        return false;
    }
    std::string chain(Method* from) const {
        std::string all;
        for (int n = 0; from && n < 12; n++) {
            all += " < " + nameOf(from);
            const auto found = met_.find(from);
            from = found == met_.end() ? nullptr : found->second.cause;
        }
        return all;
    }
};

// Whether the player starts a method by itself. It finds the methods of its own kind of objects by
// their names, and others by an attribute they have for it.
bool isStart(Method* method) {
    Image* const image = method->cls->image;
    if (method->token == image->entryPoint()) return true;
    for (const Class* cls = method->cls; cls; cls = cls->parent) if (same(cls->name, "Object") && same(cls->space, "UnityEngine")) return true;
    u32 first, last;
    attributesOf(image, method->token, first, last);
    for (u32 row = first; row < last; row++) {
        const Method* const ctor = methodFromToken(image, decode(Coded::CustomAttributeType, image->get(CUSTOM_ATTRIBUTE, row, column::ATTRIBUTE_TYPE)), {});
        if (ctor && !isLibrary(ctor->cls->image)) return true;
    }
    return false;
}

// The functions of Mono a player names. It looks for them when it starts, and gives up without them.
void compareWithPlayer(const char* path, std::vector<std::string>& absent) {
    size_t size = 0;
    const char* const data = reinterpret_cast<const char*>(sys::mapFile(path, &size));
    if (!data) { absent.push_back(std::string("the player itself: ") + path); return; }
    std::set<std::string> seen;
    for (size_t at = 1; at + 5 < size; at++) {
        if (data[at] != 'm' || data[at - 1] || memcmp(data + at, "mono_", 5)) continue;
        size_t end = at;
        while (end < size && (isalnum(u8(data[end])) || data[end] == '_')) end++;
        if (end == size || data[end]) continue;
        const std::string name(data + at, end - at);
        if (seen.insert(name).second && !sys::ownFunction(name.c_str())) absent.push_back(name);
        at = end;
    }
    if (seen.empty()) absent.push_back("any function of Mono the player asks for");
}

std::vector<std::string> librariesIn(const std::string& folder) {
    std::vector<std::string> all;
    std::u16string name;
    i32 attributes = 0, error = 0;
    const sys::Handle find = sys::files::findFirst(toUtf16(folder + "/*.dll").c_str(), name, &attributes, &error);
    if (find == -1 || !find) return all;
    do all.push_back(toUtf8(name.data(), name.size())); while (sys::files::findNext(find, name, &attributes, &error));
    sys::files::findClose(find);
    std::sort(all.begin(), all.end());
    return all;
}

void write(std::string& to, const char* what, const std::vector<std::string>& all) {
    constexpr size_t MOST = 300;
    for (size_t n = 0; n < all.size() && n < MOST; n++) to += std::string(what) + ": " + all[n] + "\n";
    if (all.size() > MOST) to += format("%s: %zu more\n", what, all.size() - MOST);
}

// The verdict says no until the very end, and where it got to: whatever breaks this off, it is a no.
struct Course {
    std::string verdict, now;
    std::vector<std::string> notes;
    void tell() const {
        std::string report = "no\nnot finished: " + now + "\n";
        write(report, "note", notes);
        sys::writeFile(verdict.c_str(), report.data(), report.size());
    }
};
Course* course;

} // namespace

void compileAll(Assembly* assembly, Report& report) {
    eachMethod(assembly, report.failed, [&](Method* method) {
        if (method->isInternal()) {
            if (!hasInternal(method)) report.absent.push_back(nameOf(method, true));
            return;
        }
        report.now = method;
        std::string why;
        if (compile(method, &why)) report.compiled++;
        else report.failed.push_back(why);
    });
}

// Whether garbage is collected in steps is settled by the game's makers in a file, or by nobody there.
std::string stepsOf(const std::string& managed) {
    const std::string key = "gc-max-time-slice=";
    size_t size = 0;
    const u8* const data = sys::mapFile((managed + "/../boot.config").c_str(), &size);
    if (!data) return "there is no boot.config";
    const std::string_view all(reinterpret_cast<const char*>(data), size);
    const size_t at = all.find(key);
    if (at == all.npos) return "boot.config does not say whether garbage is collected in steps";
    const size_t end = std::min(all.find_first_of("\r\n", at), all.size());
    return "boot.config says " + std::string(all.substr(at, std::min<size_t>(end - at, 40)));
}

bool prepareGame(const char* managed, const char* player, const char* folder) {
    const u64 begun = sys::ticks();
    const std::string code = std::string(folder) + "/code", from = sys::fullPath(managed);
    course = new Course{std::string(folder) + "/verdict", "the player", {stepsOf(from)}};
    course->tell();
    noteSink = [](const char* text) {
        if (course->notes.size() < 50) course->notes.push_back(text);
        course->tell();
    };
    std::vector<std::string> unknown;
    std::string before;
    if (wasUnserved(folder, &before)) unknown.push_back(before + ", as the game showed while it ran");
    if (player) compareWithPlayer(player, unknown);
    if (!sys::exists((from + "/mscorlib.dll").c_str())) unknown.push_back("the class library in " + from);
    std::string report;
    if (unknown.empty()) {
        course->now = "the class library";
        course->tell();
        if (!started()) { addAllInternals(); start(from.c_str()); }
        Preparation work(code.c_str());
        const auto finishes = [&] {
            if (!work.tooLarge) return true;
            course->now += ", as it took more than half of the free memory";
            course->tell();
            noteSink = nullptr;
            return false;
        };
        std::vector<std::pair<std::string, Assembly*>> game;
        for (const std::string& name : librariesIn(from)) {
            std::string why;
            // Libraries that are not C# lie among them at times.
            Assembly* const assembly = loadAssembly((from + "/" + name).c_str(), &why);
            if (assembly && !isLibrary(assembly->image)) game.emplace_back(name, assembly);
        }
        std::vector<std::string> told;                       // what is wrong is told in the second round
        for (const auto& [name, assembly] : game) eachMethod(assembly, told, [&](Method* method) { if (isStart(method)) work.reach(method, nullptr); });
        // What the engine itself throws, or starts on other threads.
        for (const char* const name : {"NullReferenceException", "IndexOutOfRangeException", "DivideByZeroException", "OverflowException", "InvalidCastException", "ArrayTypeMismatchException"}) work.reach(findMethod(findKnown("System", name), ".ctor", 0, false), nullptr);
        work.reach(findMethod(findKnown("System.Threading", "_ThreadPoolWaitCallback"), "PerformWaitCallback", 0), nullptr);
        course->now = "what the player gets to";
        course->tell();
        work.run(false);
        if (!finishes()) return false;
        for (const auto& [name, assembly] : game) {
            course->now = name;
            course->tell();
            eachMethod(assembly, work.failed, [&](Method* method) { work.look(method->cls); work.look(method, nullptr); });
            work.run(true);
            if (!finishes()) return false;
        }
        work.judge();
        const u64 bytes = work.store.bytes();
        report = work.failed.empty() && work.absent.empty() && work.store.finish() ? "yes\n" : "no\n";
        write(report, "not compiled", work.failed);
        write(report, "absent", work.absent);
        write(report, "not needed", work.spared);
        write(report, "note", course->notes);
        report += format("%u methods, %u kept in %llu KB, %.1f seconds, %llu MB at most\n", work.methods, work.store.count(), static_cast<unsigned long long>(bytes >> 10), double(sys::ticks() - begun) / 1e7, static_cast<unsigned long long>(sys::mostMemory() >> 20));
    } else {
        report = "no\n";
        write(report, "absent", unknown);
    }
    noteSink = nullptr;
    return sys::writeFile(course->verdict.c_str(), report.data(), report.size()) && startsWith(report.c_str(), "yes");
}

} // namespace clr
