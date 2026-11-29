# Specific-json
A python JSON serialisation library implemented as a C extension. 
- **Speed:** Initial benchmarks show *non-float/exponential* json data to be **on par** with `orjson` and `msgspec`.
- **Memory:** Initial benchmarks show memory usage close or sometimes less than `msgspec`.

See more at [Benchmarks](#Benchmarks).

Checked/Tested against the [JSONTestSuite](https://github.com/nst/JSONTestSuite)!

> [!IMPORTANT]
> This project is under development and not meant to be used in prod. (if ever haha)

## Features
- Extremely fast implementations
- Very low memory usage
- Allows for python like indexing, hence avoiding creation of intermediate/unused python objects.

## Benchmarks

### [Msgspec Benchmarks](https://github.com/msgspec/msgspec/blob/main/benchmarks/bench_large_json.py)
| Decoder              | decode (μs) |  vs.      |
|----------------------|:-----------:|:---------:|
| msgspec structs      | 328.80      | 1.00x     |
| msgspec              | 436.37      | 1.33x     |
| specific-json        | 493.34      | 1.50x     |
| orjson               | 520.14      | 1.58x     |
| json                 | 795.31      | 2.42x     |


### Orjson Benchmarks 

`canada.json` Fixture (Float Heavy)

| Decoder              | decode (ms) |  vs.      |
|----------------------|:-----------:|:---------:|
| orjson               | 5.813       | 1.00x     |
| msgspec              | 6.314       | 1.09x     |
| specific-json        | 21.018      | 3.62x     |
| json                 | 29.869      | 5.14x     |

`citm_catalog.json` Fixture (Object, Nested Structures, key & integer parsing)

| Decoder              | decode (ms) |  vs.      |
|----------------------|:-----------:|:---------:|
| orjson               | 2.375       | 1.00x     |
| specific-json        | 2.722       | 1.15x     |
| msgspec              | 2.731       | 1.15x     |
| json                 | 6.786       | 2.86x     |

`github.json` Fixture (General API response)

| Decoder              | decode (ms) |  vs.      |
|----------------------|:-----------:|:---------:|
| msgspec              | 0.088       | 1.00x     |
| orjson               | 0.113       | 1.28x     |
| specific-json        | 0.129       | 1.47x     |
| json                 | 0.163       | 1.85x     |

`twitter.json` Fixture (String & Unicode heavy)

| Decoder              | decode (ms) |  vs.      |
|----------------------|:-----------:|:---------:|
| orjson               | 1.000       | 1.00x     |
| msgspec              | 1.245       | 1.25x     |
| specific-json        | 1.717       | 1.72x     |
| json                 | 3.509       | 3.51x     |


Do take these benchmarks with a pinch of salt, these are results on my machine (Windows) and they have been modified to fit in one file for convenience.
A more reliable benchmark will be used and uploaded in the future hopefully.

## Installing
**All major platforms** are supported on [Pypi](https://pypi.org/manage/project/specific-json/releases/)!

> [!NOTE]
> Python 3.12+ is required!

```sh
#windows
py -m pip install -U specific-json

#linux/macos
python3 -m pip install -U specific-json
```

## Compiling
If you want to build this yourself, run this command to compile the extension in the root directory.
```
py setup.py build_ext --inplace
```

## Example
```python
from specific_json import json_decode

json_str = \
"""
{
  "name": "Sacul",
  "active": true,
  "tags": ["python", "c", "json"]
}
"""

def main():
    whole_obj = json_decode(json_str)

    is_active = json_decode(json_str, "active")
    first_tag = json_decode(json_str, "tags", 0)

    print(whole_obj)
    print(is_active)
    print(first_tag)

if __name__ == "__main__":
    main()
```
## Development
The project is currently incomplete, see the [TODO](https://github.com/Sacul0457/specific-json/issues/1).
