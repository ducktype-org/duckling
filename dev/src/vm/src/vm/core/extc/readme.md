# External C functions

C++ functions registered in a VM process and called from bytecode with `call_cfunc`.

| Header | Contents |
|---|---|
| `extc_function.hpp` | Registering plain C++ functions. Start here. |
| `extc.hpp` | `ExtCContext`, what a function can do with the VM during its call. |
| `extc_types.hpp` | Function, argument, result and error types. |
| `extc_invoke.hpp` | For VM implementations only. |

## Registering a function

```cpp
#include <vm/core/extc/extc_function.hpp>

i64 add(i64 a, i64 b) { return a + b; }

vm::api::loadCode(pid, { .external_c_functions = { VM_EXT_C_FUNC(add) } });
```

`VM_EXT_C_FUNC(f)` registers `f` under its unqualified name, `VM_EXT_C_FUNC_AS("name", f)` under
another one. A call in bytecode initialises the result variables, then the arguments, and the call
takes the arguments:

```
init_pany_type res, i64;
init_pany_type a, i64;
init_pany_type b, i64;
call_cfunc add;
```

The function may also:
- take an `vm::ExtCContext&` as its first parameter;
- return several results as a `std::tuple`;
- fail by returning a `std::expected<..., vm::ExtCError>`.

## Types

The VM type of each parameter and result comes from its C++ type through `vm::extc::VmType`:

| C++ | VM |
|---|---|
| integers | the VM integer of the same size (`i8` ... `i64`) |
| `bool` | `i8` |
| `f32`, `float` | `f32` |
| `f64`, `double` | `f64` |
| `T*` | `opaque_ptr` |
| `vm::extc::Value<"T">` | `T`, passed as a VMValue |
| `vm::extc::Owned<"T">` | `T`, a VMValue the function owns (results only) |

Other trivially copyable C++ types can be mapped by specialising `VmType`:

```cpp
template<>
struct vm::extc::VmType<Celsius> final {
    static constexpr const char* NAME = "f64";
    static constexpr usize       SIZE = sizeof(Celsius);
};
```

When the function is loaded, the VM checks that each VM type exists and has the size of its C++
type. A type defined by a program has to be loaded before the function, or in the same
`loadCode` call.

## Calling conventions

Each function uses one of two conventions. For a typed function it is picked from the signature.

- **Raw**: the function reads its arguments and writes its results as bytes, directly in the
  VM's variables. No values are created, so a call costs less than a VM function call.
  Each VM implementation limits the VM types this works for; the safe VM allows trivially
  copyable types only, so no VM pointers and no variants.
- **Value**: arguments and results are VMValues, so any VM type works, but each call creates and
  frees one VMValue per argument and result.

A typed function uses the value convention when a parameter is a `vm::extc::Value<"T">` or a
result is a `vm::extc::Owned<"T">`, otherwise the raw one. Parameters and results of C++ types are copied as bytes in both
conventions, so their VM types must be allowed in the raw convention; the loader rejects the
function otherwise. A VM pointer or variant is therefore taken as a `Value`.

```cpp
// value convention: `text` can be any VM type
i64 length(vm::extc::Value<"string"> text);
```

A `Value` is a copy of the caller's variable that the VM frees after the call. Data behind a
pointer in it is shared, not copied.

## Failing

A function fails by returning an `ExtCError` in a `std::expected`, or by throwing. The calling VM
thread then panics with `External C function failed: '<name>': <message>`. Only the exceptions
that end the process pass through.

```cpp
std::expected<i64, vm::ExtCError> parse(Text* text) {
    if (text->empty()) return std::unexpected(vm::ExtCError("empty text"));
    return text->toInt();
}
```

## Threads

- A function runs on the VM thread that called it, while that thread holds its process's GIL. In
  one process, external C functions never run at the same time, and no other VM thread of the
  process runs until the function returns or calls a VM function. VM code it calls can let other
  threads run, and their external C functions with them.
- The `ExtCContext` and the values a function gets are valid only during its call, on that thread.
- The user data is shared by every call of the function. If the same object is registered in
  several processes, those calls can run at the same time.

## Calling VM functions

A function can call VM functions of its process, in either convention:

```cpp
std::expected<i64, vm::ExtCError> quadruple(vm::ExtCContext& ctx, i64 x) {
    EXTC_TRY(twice, vm::extc::call<i64>(ctx, "double", x));
    return twice * 2;
}
```

- `vm::extc::call<RS...>(ctx, name, args...)` takes the C++ types of the results as `RS` and
  returns `void`, the result, or a `std::tuple` of them. The arguments must have exactly the
  parameter types and the results the types in `RS`, otherwise the call returns an error.
- Looking a function up by name happens on every call. For repeated calls, keep the handle from
  `ctx.findFunction(name)` and pass it instead of the name. A handle only works in the process it
  came from.
- A function value is turned into a handle with `ctx.functionFromValue(value)`, or
  `ctx.functionFromBytes(call.args[i])` in the raw convention.
- `EXTC_TRY(var, expr)` declares `var` as the value of `expr`, or returns its error from the
  function. `EXTC_TRY_VOID(expr)` does the same for a call without results.

A panic in the called code comes back as an `ExtCError` with the VM stack trace. Returning it
makes the caller panic with that error and trace, which shows the function as a
`[native] <name>` frame. The function can also handle it and go on, but the VM state the failed
code left is not rolled back: a mutex it locked stays locked, a global it was changing stays half
changed. Handle a panic only when the called code cannot leave such state behind; otherwise return
it.

A `vm::extc::Value` argument can be passed on to a VM function. A result of any VM type is kept as
a `vm::extc::Owned<"T">`:

```cpp
std::expected<vm::extc::Owned<"shape">, vm::ExtCError> grow(
    vm::ExtCContext& ctx, vm::extc::Value<"shape"> shape
) {
    EXTC_TRY(bigger, vm::extc::call<vm::extc::Owned<"shape">>(ctx, "scale", shape, f64{ 2.0 }));
    return bigger;
}
```

An `Owned` frees its value when destroyed, unless the function returns it, which hands it to the
VM. It must not outlive the call of the function.

## Hand-written functions

Without the typed wrapper, a function is registered as a `vm::code::ExternalCFunction`. Its
`function` is an `ExtCRawFunction` or an `ExtCValueFunction`, which sets the convention.

```cpp
vm::ExtCRawReturn add(vm::ExtCContext& ctx, const vm::ExtCRawCall& call) {
    vm::safeWriteBytes(call.results[0], vm::safeReadPointerBytes<i64>(call.args[0])
                                        + vm::safeReadPointerBytes<i64>(call.args[1]));
    return {};  // or `return ctx.fail(error);`
}

vm::ExtCValueReturn copy(vm::ExtCContext& ctx, vm::ExtCValueArgs args) {
    auto result = ctx.createResultVMValue(0);
    if (!result.has_value()) return std::unexpected(std::move(result.error()));
    (*result)->importDataFrom(*args[0]);
    vm::ExtCValueResults results;
    results.push_back(std::move(*result));
    return results;
}
```

- A raw function's result variables hold the caller's current values, so it must write every
  result.
- A value function returns one value per result type, in order, made with `createResultVMValue` or
  `createVMValue`. The VM takes the returned values. Any other value it creates must be freed with
  `ExtCContext::freeVMValue`, also on an error path, or it leaks.

## Limits

- Programs compiled by `duckc` call external C functions with at most one result. Several
  results work from hand-written bytecode.
- At most 16 calls from external C functions can be nested on one thread; a deeper call returns
  an error. Each level also uses the thread's C++ stack.
- A debugger does not stop in VM code called by an external C function: a pause waits until the
  function returns, and breakpoints in that code are ignored. Stopping the process still works.
