## Template argument deduction

What works, what doesn't.

1. Simple deduction of argument:
```dk
template(T: type)
fun foo(arg: T) -> bool = true;

foo(10); # T -> i32
```

2. We evaluate from left to right, after determining some template parameter during the process, we keep it for the rest of the parameters:
```dk
template(T: type)
fun foo(arg: T, arg2: T) -> bool = true;

foo(10i64, 10); # T -> i64, valid
```

3. But that doesn't work for type pattern inside one parameter type, for example:
```dk
template(T: type)
fun foo(arg: (T, T)) -> bool = true;

foo((10i64, 10)); # could not deduce (but we can change it)
```

4. It also does pretty exhaustive pattern matching:
```
# strips ref/box
param: ref T; given (value: ref i32) -> T = i32
# strips ptr/manyptr/slice/cptr etc.
param: cptr T; given (value: cptr i32) -> T = i32
# tuples also
param: (T, U); given (10, true) -> T = i32, U = bool
# variants also (if deterministic)
param: T | i32; given (value: bool | i32) -> T = bool
# template parameter types also
param: List[T]; given (value: List[i32]) -> T = i32
# nested ones also
param: List[cptr T]; given (value: List[cptr i32]) -> T = i32
# function types, the kind of the function has to match
param: funptr(T, i32) -> U; given (value: funptr(i32, i32) -> bool) -> T = i32, U = bool
```

5. We can have reference kind deduction for "perfect forwarding"
```dk
template(T: type, refkind: typeoperator)
fun foo(arg: refkind T) -> refkind T = arg;

foo(10); # deduces T = i32, refkind = direct
var x = 30;
foo(&x); # deduces T = i32, refkind = ref
```

6. We can apply refkind in any place we want to in the function or the parameter:
```dk
template(T: type, refkind: typeoperator)
fun foo(arg: (refkind T, i32)) -> bool = {
    const Value = refkind i32;
    return true;
}

foo((new 10i64, 10)); # refkind = box, T = i64
```

7. The template parameter deduction takes into account all of the variant alternatives solutions (up to some point),
and information from all of the parameters.

```dk
template(T: type, U: type)
fun foo(arg1: (T | U), arg2: U) -> bool = true;

var a: i32 | i64 = 10;

foo(a, 10i64); # we deduced U = i64 because of the second parameter, hence T = i32
```

8. This deduction also works through the types that are constructed in function calls for example:
```dk
fun orBool(T: type) -> type = T | bool;

template(T: type)
fun foo(arg1: orBool(T)) -> bool = true;

var x: i32 | bool = 10;
foo(x); # T = i32
```

## Limitations
9. As shown in 3., inside one parameter the matching should be exact.

```dk
template(T: type)
fun foo(arg: (T, T)) -> bool = true;

foo((10i64, 10)); # could not deduce (but we can change it)
```

10. Also it is possible to have many solutions due to variants, we also fail there if it is ambiguous.

```dk
template(T: type, U: type)
fun foo(arg: T | U) -> bool = true;

var a: i32 | i64 = 0;
foo(a); # ambiguous
```

11. Also it's not possible to have custom name for the `refkind` or many `refkind` parameters.
```dk
template(T: type, refkind2: typeoperator)
fun foo(arg: refkind2 T) -> bool = true;

foo(10); # error: `refkind2 T` is read as the suffix operator `T` applied to `refkind2`, no matching functions are found
```

12. Also when we have too many solutions (like 5! when we have 5 variants alternatives) we give up.
We hold up to 64 solutions at each moment:

```dk
template(T1: type, T2: type, T3: type, T4: type, T5: type)
fun foo(arg: T1 | T2 | T3 | T4 | T5) -> bool = true;

var a: i8 | u8 | i16 | u16 | i32 = 10;
foo(a); # overflow, if not overflow also would be ambiguous
```

13. We can't deduce the integral parameters, so array length deduction doesn't work.

```dk
template(T: type, N: i64)
fun foo(arg: T[N]) -> bool = true;

foo([1, 2, 3]); # doesn't work
```

The only deducible types are `type` and `typeoperator`.

14. A parameter type can depend on a condition on a template parameter, like comparing against the `T`. The
deduction matches the type built for the placeholder, so after baking the instance with the deduced arguments, we
check that every parameter type is the pattern with the deduced arguments put in place of the placeholders.

```dk
template(T: type)
fun foo(x: if T != i32 then T else bool) -> bool = true;

foo(10); # deduces T = i32, but then the parameter type is bool, so the deduction fails
```
The check skips variants, because putting a variant or one of the other alternatives in place of a placeholder
flattens the variant. A condition inside a variant parameter type is not detected. See #4370.
