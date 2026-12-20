#include "kernel/js_runtime.hpp"

#include <quickjs.h>

#include <chrono>
#include <cmath>

namespace js_runtime {
namespace {

constexpr size_t output_limit = 64 * 1024;
using Clock = std::chrono::steady_clock;

struct Value {
  JSContext* ctx;
  JSValue v;

  Value(JSContext* ctx, JSValue v) : ctx(ctx), v(v) {}
  Value(const Value&) = delete;
  Value& operator=(const Value&) = delete;
  ~Value() { JS_FreeValue(ctx, v); }
};

// QuickJS encodes lone UTF-16 surrogates as invalid UTF-8. Replace those
// sequences before returning text to ImGui or the daemon's JSON serializer.
void append_text(std::string& out, const char* data, size_t size) {
  size_t offset = out.size();
  out.append(data, size);
  for (size_t i = offset; i + 2 < out.size(); ++i) {
    if ((unsigned char)out[i] == 0xed && (unsigned char)out[i + 1] >= 0xa0)
      out.replace(i, 3, "\xef\xbf\xbd");
  }
}

// Use a fresh realm and heap on every invocation, including cache hits.
struct Engine {
  JSRuntime* rt = JS_NewRuntime();
  JSContext* ctx = nullptr;
  Clock::time_point deadline = Clock::now() + std::chrono::seconds(1);
  std::string out, err;
  bool overflow = false;

  enum class Mode { Execute, Compile };
  explicit Engine(Mode mode = Mode::Execute) {
    if (!rt) return;
    JS_SetMemoryLimit(rt, 16 * 1024 * 1024);
    JS_SetMaxStackSize(rt, 192 * 1024);
    JS_SetCanBlock(rt, false);
    JS_SetInterruptHandler(rt, [](JSContext*, void* opaque) -> int {
      auto* engine = static_cast<Engine*>(opaque);
      return engine->overflow || Clock::now() >= engine->deadline;
    }, this);
    // The compile-only pass needs the parser, not an entire ES environment.
    // Always execute bytecode in a separate, fully initialized realm.
    if (mode == Mode::Compile) {
      ctx = JS_NewContextRaw(rt);
      if (ctx) {
        JS_AddIntrinsicEval(ctx);
        JS_AddIntrinsicRegExpCompiler(ctx);
      }
    } else {
      ctx = JS_NewContext(rt);
    }
    if (ctx) JS_SetContextOpaque(ctx, this);
  }

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  ~Engine() {
    if (ctx) JS_FreeContext(ctx);
    if (rt) JS_FreeRuntime(rt);
  }

  template<typename T>
  Result<T> error() const {
    if (overflow) return {.err = Err::Overflow, .msg = "JavaScript output exceeds 64 KiB"};
    if (Clock::now() >= deadline) return {.err = Err::Overflow, .msg = "JavaScript time limit exceeded"};
    if (!ctx) return {.err = Err::Tool, .msg = "Could not initialize JavaScript"};
    Value exception(ctx, JS_GetException(ctx));
    size_t size = 0;
    const char* data = JS_ToCStringLen(ctx, &size, exception.v);
    std::string message = "JavaScript error";
    if (data && size && size <= 4096) {
      message += ": ";
      append_text(message, data, size);
    }
    JS_FreeCString(ctx, data);
    return {.err = Err::Tool, .msg = message};
  }

  bool append(std::string& stream, JSValueConst value, char separator = '\0') {
    size_t size = 0;
    const char* data = JS_ToCStringLen(ctx, &size, value);
    if (!data) return false;
    if (overflow || out.size() + err.size() + size + (separator != '\0') > output_limit) {
      overflow = true;
      JS_ThrowRangeError(ctx, "Output limit exceeded");
    } else {
      append_text(stream, data, size);
      if (separator) stream.push_back(separator);
    }
    JS_FreeCString(ctx, data);
    return !overflow;
  }

  static JSValue print(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int is_error) {
    auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(ctx));
    auto& stream = is_error ? engine.err : engine.out;
    for (int i = 0; i < argc; ++i) {
      if (!engine.append(stream, argv[i], i + 1 == argc ? '\n' : ' ')) return JS_EXCEPTION;
    }
    if (!argc) {
      Value empty(ctx, JS_NewString(ctx, ""));
      if (JS_IsException(empty.v) || !engine.append(stream, empty.v, '\n')) return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
  }

  JSValue load(const ByteVec& bytecode) {
    if (bytecode.empty()) return JS_ThrowTypeError(ctx, "Empty JavaScript bytecode");
    Value global(ctx, JS_GetGlobalObject(ctx));
    Value console(ctx, JS_NewObject(ctx));
    auto bind = [&](JSValue obj, const char* name, int is_error) {
      JSValue f = JS_NewCFunctionMagic(ctx, print, name, 0, JS_CFUNC_generic_magic, is_error);
      return !JS_IsException(f) && JS_SetPropertyStr(ctx, obj, name, f) >= 0;
    };
    if (JS_IsException(console.v) || !bind(global.v, "print", 0) ||
        !bind(console.v, "log", 0) || !bind(console.v, "error", 1) ||
        JS_SetPropertyStr(ctx, global.v, "console", JS_DupValue(ctx, console.v)) < 0)
      return JS_EXCEPTION;

    JSValue script = JS_ReadObject(ctx, bytecode.data(), bytecode.size(), JS_READ_OBJ_BYTECODE);
    if (JS_IsException(script)) return JS_EXCEPTION;
    Value entry(ctx, JS_EvalFunction(ctx, script));  // consumes script
    if (JS_IsException(entry.v)) return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, entry.v) || JS_IsAsyncFunction(entry.v))
      return JS_ThrowTypeError(ctx, "Expected synchronous function main(argv, cwd)");
    return JS_DupValue(ctx, entry.v);
  }
};

}  // namespace

std::string abi() {
  return std::string("quickjs-ng/") + JS_GetVersion() + "/bluebookos-1/" + std::to_string(sizeof(void*) * 8);
}

Result<ByteVec> compile(const std::string& source) {
  if (source.empty() || source.find('\0') != std::string::npos)
    return {Err::Tool, {}, "Empty or invalid JavaScript source"};
  if (source.size() > 64 * 1024) return {Err::Overflow, {}, "JavaScript exceeds 64 KiB"};
  Engine engine(Engine::Mode::Compile);
  auto* ctx = engine.ctx;
  if (!ctx) return engine.error<ByteVec>();
  // Resolve the entry point in the same lexical scope as the declarations.
  const std::string script = source + "\n;main;";
  Value compiled(ctx, JS_Eval(ctx, script.c_str(), script.size(), "plugin.js",
                              JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY | JS_EVAL_FLAG_STRICT));
  if (JS_IsException(compiled.v)) return engine.error<ByteVec>();
  size_t size = 0;
  auto* data = JS_WriteObject(ctx, &size, compiled.v, JS_WRITE_OBJ_BYTECODE | JS_WRITE_OBJ_STRIP_SOURCE);
  if (!data) return engine.error<ByteVec>();
  ByteVec bytes(data, data + size);
  js_free(ctx, data);
  return {Err::Ok, std::move(bytes), {}};
}

Result<void> validate(const ByteVec& bytecode) {
  Engine engine;
  if (!engine.ctx) return engine.error<void>();
  Value entry(engine.ctx, engine.load(bytecode));
  if (JS_IsException(entry.v) || engine.overflow) return engine.error<void>();
  return {};
}

Result<json> run(const ByteVec& bytecode, const std::vector<std::string>& argv,
                 const std::string& cwd, const std::string& input) {
  Engine engine;
  auto* ctx = engine.ctx;
  if (!ctx) return engine.error<json>();
  // Build argv directly in the fresh realm, before plugin code can change
  // array prototypes. This avoids reparsing user input on every cache hit.
  Value array(ctx, JS_NewArray(ctx));
  if (JS_IsException(array.v)) return engine.error<json>();
  for (size_t i = 0; i < argv.size(); ++i) {
    JSValue arg = JS_NewStringLen(ctx, argv[i].data(), argv[i].size());
    if (JS_IsException(arg) || JS_SetPropertyUint32(ctx, array.v, i, arg) < 0)
      return engine.error<json>();
  }
  Value path(ctx, JS_NewStringLen(ctx, cwd.data(), cwd.size()));
  Value stdin_text(ctx, JS_NewStringLen(ctx, input.data(), input.size()));
  if (JS_IsException(path.v) || JS_IsException(stdin_text.v)) return engine.error<json>();
  Value main(ctx, engine.load(bytecode));
  if (JS_IsException(main.v) || engine.overflow) return engine.error<json>();
  JSValueConst params[] = {array.v, path.v, stdin_text.v};
  Value result(ctx, JS_Call(ctx, main.v, JS_UNDEFINED, 3, params));
  if (JS_IsException(result.v) || engine.overflow) return engine.error<json>();

  int code = 0;
  if (JS_IsPromise(result.v)) return {Err::Tool, {}, "main must be synchronous"};
  if (JS_IsObject(result.v)) {
    Value output(ctx, JS_GetPropertyStr(ctx, result.v, "stdout"));
    if (JS_IsException(output.v)) return engine.error<json>();
    Value errors(ctx, JS_GetPropertyStr(ctx, result.v, "stderr"));
    if (JS_IsException(errors.v)) return engine.error<json>();
    Value status(ctx, JS_GetPropertyStr(ctx, result.v, "code"));
    if (JS_IsException(status.v)) return engine.error<json>();
    if (JS_IsUndefined(output.v) && JS_IsUndefined(errors.v) && JS_IsUndefined(status.v))
      return {Err::Tool, {}, "Expected {stdout, stderr, code} from main"};
    if (!JS_IsUndefined(output.v) && !engine.append(engine.out, output.v)) return engine.error<json>();
    if (!JS_IsUndefined(errors.v) && !engine.append(engine.err, errors.v)) return engine.error<json>();
    if (!JS_IsUndefined(status.v)) {
      double number;
      if (!JS_IsNumber(status.v) || JS_ToFloat64(ctx, &number, status.v) < 0 ||
          number < 0 || number > 255 || std::trunc(number) != number)
        return {Err::Tool, {}, "Expected an integer exit code from 0 to 255"};
      code = static_cast<int>(number);
    }
  } else if (!JS_IsUndefined(result.v) && !JS_IsNull(result.v)) {
    if (!engine.append(engine.out, result.v)) return engine.error<json>();
  }
  if (engine.overflow || Clock::now() >= engine.deadline) return engine.error<json>();
  return {Err::Ok, {{"stdout", engine.out}, {"stderr", engine.err}, {"code", code}}, {}};
}

}  // namespace js_runtime
