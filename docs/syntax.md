## Syntax

**Saynaa** syntax is designed to be familiar to people coming from C-like languages like Lua, Python, Ruby and many more.
>In Saynaa semicolon separator **;** is optional.


What Saynaa code looks like:
```ruby
  for i in 0..10 do
    print("Hello World")
  end
```

### Comments
Saynaa supports both line comments:
```ruby
  #  This is a line comment
  // This is a line comment
```
and block comments:
```ruby
  /*
    This
    is
    a
    multi-line
    comment
  */
```
While Saynaa uses C-Style comments, Saynaa still supports the common "#!" shebang to tell your shell what program to execute the file with. However, the shebang must be on the first line of the file in order to use it in this way:
```ruby
  #!/path/to/saynaa

  function hello(year)
    print("Happy New Year $year")
  end
  hello(2023);
```

## Code blocks

All blocks are closed with the `end` keyword.
Blocks start with either a new line or a "block entering keyword" (`do` or `then`). 

For single-line blocks, these keywords are required:
*   `if` blocks use `then`.
*   `while` and `for` loops use `do`.

For multi-line blocks (where a newline follows the condition), these keywords are optional but recommended for clarity.

```ruby
  # Single line: `do` is required.
  while cond do something() end

  # Multi-line: `do` is optional.
  for i in 0..10
    print('$i')
  end

  # Single line: `then` is required.
  if cond then statement() end

  # Multi-line: `then` is optional.
  if cond1 then
    foo()
  else if cond2
    bar()
  else
    baz()
  end
```


## Exceptions

`raise <expression>` raises an instance of a class derived from `BaseException`.
The built in hierarchy is:

```text
BaseException
└── Exception
    ├── ValueError
    ├── TypeError
    ├── RuntimeError
    ├── ArithmeticError
    │   └── ZeroDivisionError
    ├── IOError
    ├── IndexError
    ├── KeyError
    ├── NameError
    └── AssertionError
```

`try` blocks use `catch <Class> as <name>` handlers and an optional `finally`
block. Handlers are checked in declaration order and use the class hierarchy,
not class names, so a subclass is caught by any of its ancestors. `finally`
executes on every exit path, including returns, breaks and continues.

```ruby
try
  risky_operation()
catch ValueError as err
  print("Value error: ${err}")
catch Exception as err
  print("General error: ${err}")
finally
  cleanup()
end

# Single-line form
try risky_operation() catch ValueError as err print(err) end
```

### Reserved Keywords
Like many other programming languages Saynaa has some reserved keywords that assume a very specific meaning in the context of the source code:
```ruby
  if elif else class import function do end
  from as null in is and or not true false this
  super break while for continue return then
```

### Identifiers
Identifiers represent a naming rule used to identify objects inside your source code. Saynaa is a case-sensitive language. Identifiers start with a letter or underscore and may contain letters, digits, and underscores:
```ruby
  a
  _thisIsValid
  Hello_World
  foo123
  BYE_BYE
```
