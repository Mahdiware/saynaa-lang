# dns

Hostname resolution and a from-scratch DNS wire-format parser/query engine.
The system resolver (`getaddrinfo`/`getnameinfo`) is used for ordinary lookups;
raw queries are encoded and decoded by the module itself over UDP.

## Functions

| Function | Description |
| --- | --- |
| `resolve(host, [family]) -> Map` | Returns `{hostname, addresses: List, family}` using the system resolver. |
| `lookup(host, [family]) -> List` | Returns a list of numeric address strings. |
| `reverse(address) -> String\|Null` | Reverse lookup; null on failure. |
| `get_servers() -> List` | Nameservers parsed from `/etc/resolv.conf`. |
| `parse(data) -> Map` | Parses a raw DNS response message (binary-safe string). |
| `query(name, type, [server], [port]) -> Map` | Sends a UDP DNS query (default server from `/etc/resolv.conf`, port 53) and parses the reply. |
| `a(name, [server]) -> List` | A (IPv4) records. |
| `aaaa(name, [server]) -> List` | AAAA (IPv6) records. |
| `mx(name, [server]) -> List` | MX records as `"preference host"` strings. |
| `ns(name, [server]) -> List` | NS records. |
| `txt(name, [server]) -> List` | TXT records. |
| `cname(name, [server]) -> List` | CNAME records. |

`type` may be a numeric record type or one of the strings `A`, `NS`, `CNAME`,
`SOA`, `PTR`, `MX`, `TXT`, `AAAA`, `SRV`. Constants with those names are also
defined on the module, as are `AF_INET` and `AF_INET6`.

### Response map

`query()` and `parse()` return:

```
{
  id: Number,
  flags: Number,
  rcode: Number,
  rcode_name: String,
  truncated: Bool,
  answers: List,
  authorities: List,
  additionals: List
}
```

Each entry in a record list is a map with `name`, `type`, `type_name`, `ttl`
and `data`. Supported data decoders: A, AAAA, CNAME, NS, PTR, MX, TXT, SOA,
SRV; unknown types return the first 80 bytes of RDATA as hex.

## Error behaviour

Lookup failures use `gai_strerror()` (e.g. `DNS lookup of 'x' failed: Name or
service not known`). Raw queries validate the transaction ID and QR bit,
report non-zero rcodes by name, retry once on timeout with a 3-second socket
timeout, and reject truncated or malformed messages with bounds-checked
parsing. All errors are ordinary runtime errors usable with `pcall()`.

## Dependencies

POSIX sockets and `/etc/resolv.conf`; `getaddrinfo`/`getnameinfo`. On Windows
the system resolver is used for `resolve`/`lookup`/`reverse`, while raw
queries need a reachable nameserver passed explicitly.

## Example

```ruby
import dns

info = dns.resolve("localhost")
print(info["addresses"][0])

answers = dns.query("example.com", dns.A)
for record in answers["answers"]
	print(record["type_name"] + " " + record["data"])
end
```
