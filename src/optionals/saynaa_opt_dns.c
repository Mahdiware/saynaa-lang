/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "net/saynaa_net.h"

#include <stdint.h>

#define DNS_HEADER_SIZE 12
#define DNS_BUFFER_SIZE 8192
#define DNS_TIMEOUT 3.0

/*****************************************************************************/
/* DNS CONSTANTS                                                               */
/*****************************************************************************/

enum {
  DNS_TYPE_A = 1,
  DNS_TYPE_NS = 2,
  DNS_TYPE_CNAME = 5,
  DNS_TYPE_SOA = 6,
  DNS_TYPE_PTR = 12,
  DNS_TYPE_MX = 15,
  DNS_TYPE_TXT = 16,
  DNS_TYPE_AAAA = 28,
  DNS_TYPE_SRV = 33,
};

static const char* dnsTypeName(uint16_t type) {
  switch (type) {
    case DNS_TYPE_A: return "A";
    case DNS_TYPE_NS: return "NS";
    case DNS_TYPE_CNAME: return "CNAME";
    case DNS_TYPE_SOA: return "SOA";
    case DNS_TYPE_PTR: return "PTR";
    case DNS_TYPE_MX: return "MX";
    case DNS_TYPE_TXT: return "TXT";
    case DNS_TYPE_AAAA: return "AAAA";
    case DNS_TYPE_SRV: return "SRV";
    default: return "UNKNOWN";
  }
}

static const char* dnsRcodeName(int rcode) {
  switch (rcode) {
    case 0: return "NOERROR";
    case 1: return "FORMERR";
    case 2: return "SERVFAIL";
    case 3: return "NXDOMAIN";
    case 4: return "NOTIMP";
    case 5: return "REFUSED";
    default: return "UNKNOWN";
  }
}

/*****************************************************************************/
/* NAME ENCODING / DECODING                                                    */
/*****************************************************************************/

static uint16_t dnsRead16(const uint8_t* data) {
  return (uint16_t) ((data[0] << 8) | data[1]);
}

static uint32_t dnsRead32(const uint8_t* data) {
  return ((uint32_t) data[0] << 24) | ((uint32_t) data[1] << 16) |
         ((uint32_t) data[2] << 8) | (uint32_t) data[3];
}

// Reads a possibly compressed DNS name into [out]. Returns the offset just
// after the name in the original message, or -1 on malformed input.
static int dnsReadName(const uint8_t* data, size_t length, size_t offset,
                       char* out, size_t out_size) {
  size_t written = 0;
  size_t cursor = offset;
  size_t jump = (size_t) -1;
  int hops = 0;

  for (;;) {
    if (cursor >= length || hops++ > 128)
      return -1;
    uint8_t label_length = data[cursor++];
    if (label_length == 0)
      break;

    if ((label_length & 0xc0) == 0xc0) {
      if (cursor >= length)
        return -1;
      size_t pointer = ((size_t) (label_length & 0x3f) << 8) | data[cursor++];
      if (jump == (size_t) -1)
        jump = cursor;
      if (pointer >= length)
        return -1;
      cursor = pointer;
      continue;
    }
    if (label_length > 63 || cursor + label_length > length)
      return -1;

    if (written > 0 && written + 1 < out_size)
      out[written++] = '.';
    if (written + label_length >= out_size)
      return -1;
    memcpy(out + written, data + cursor, label_length);
    written += label_length;
    cursor += label_length;
  }

  out[written] = '\0';
  return (int) ((jump == (size_t) -1) ? cursor : jump);
}

static int dnsSkipName(const uint8_t* data, size_t length, size_t offset) {
  char scratch[512];
  return dnsReadName(data, length, offset, scratch, sizeof(scratch));
}

static bool dnsEncodeName(NetBuffer* query, const char* name) {
  if (name == NULL || name[0] == '\0')
    return false;

  const char* cursor = name;
  while (*cursor != '\0') {
    const char* dot = strchr(cursor, '.');
    size_t length = (dot != NULL) ? (size_t) (dot - cursor) : strlen(cursor);
    if (length == 0 || length > 63)
      return false;
    uint8_t size_byte = (uint8_t) length;
    if (!netBufferAppend(query, &size_byte, 1) ||
        !netBufferAppend(query, cursor, length))
      return false;
    cursor = (dot != NULL) ? dot + 1 : cursor + length;
  }
  uint8_t terminator = 0;
  return netBufferAppend(query, &terminator, 1);
}

/*****************************************************************************/
/* RESPONSE PARSER                                                             */
/*****************************************************************************/

static const char* dnsRdataToString(VM* vm, const uint8_t* data, size_t length,
                                    size_t rdata_offset, uint16_t type,
                                    uint16_t class_code, size_t total_length,
                                    char* out, size_t out_size) {
  (void) class_code;
  const uint8_t* record = data + rdata_offset;
  if (rdata_offset > total_length || length > total_length - rdata_offset)
    return NULL;

  switch (type) {
    case DNS_TYPE_A: {
      if (length != 4)
        return NULL;
      return inet_ntop(AF_INET, record, out, (socklen_t) out_size);
    }
    case DNS_TYPE_AAAA: {
      if (length != 16)
        return NULL;
      return inet_ntop(AF_INET6, record, out, (socklen_t) out_size);
    }
    case DNS_TYPE_CNAME:
    case DNS_TYPE_NS:
    case DNS_TYPE_PTR: {
      if (dnsReadName(data, total_length, rdata_offset, out, out_size) < 0)
        return NULL;
      return out;
    }
    case DNS_TYPE_MX: {
      if (length < 3)
        return NULL;
      char name[512];
      if (dnsReadName(data, total_length, rdata_offset + 2, name,
                      sizeof(name)) < 0)
        return NULL;
      snprintf(out, out_size, "%u %s", (unsigned) dnsRead16(record), name);
      return out;
    }
    case DNS_TYPE_SOA: {
      char primary[512], mailbox[512];
      if (dnsReadName(data, total_length, rdata_offset, primary,
                      sizeof(primary)) < 0)
        return NULL;
      int second = dnsSkipName(data, total_length, rdata_offset);
      if (second < 0 ||
          dnsReadName(data, total_length, (size_t) second, mailbox,
                      sizeof(mailbox)) < 0)
        return NULL;
      snprintf(out, out_size, "%s %s", primary, mailbox);
      return out;
    }
    case DNS_TYPE_SRV: {
      if (length < 7)
        return NULL;
      char target[512];
      if (dnsReadName(data, total_length, rdata_offset + 6, target,
                      sizeof(target)) < 0)
        return NULL;
      snprintf(out, out_size, "%u %u %u %s",
               (unsigned) dnsRead16(record), (unsigned) dnsRead16(record + 2),
               (unsigned) dnsRead16(record + 4), target);
      return out;
    }
    case DNS_TYPE_TXT: {
      size_t offset = rdata_offset;
      size_t end = rdata_offset + length;
      size_t written = 0;
      while (offset < end && written + 1 < out_size) {
        size_t chunk = data[offset++];
        if (offset + chunk > end)
          return NULL;
        size_t copy = (chunk < out_size - written - 1) ? chunk
                                                       : out_size - written - 1;
        memcpy(out + written, data + offset, copy);
        written += copy;
        offset += chunk;
      }
      out[written] = '\0';
      return out;
    }
    default: {
      size_t count = (length < 80) ? length : 80;
      for (size_t i = 0; i < count; i++)
        snprintf(out + i * 2, out_size - i * 2, "%02x", record[i]);
      return out;
    }
  }
}

// Parses a complete DNS message from [data] into a Saynaa map at [out_slot].
static bool dnsParseMessage(VM* vm, const uint8_t* data, size_t length,
                            int out_slot) {
  if (data == NULL || length < DNS_HEADER_SIZE) {
    NET_ERROR(vm, "DNS response is too short.");
    return false;
  }

  uint16_t id = dnsRead16(data);
  uint16_t flags = dnsRead16(data + 2);
  uint16_t counts[4];
  for (int i = 0; i < 4; i++)
    counts[i] = dnsRead16(data + 4 + i * 2);

  size_t offset = DNS_HEADER_SIZE;
  for (uint16_t i = 0; i < counts[0]; i++) {
    int next = dnsSkipName(data, length, offset);
    if (next < 0 || (size_t) next + 4 > length) {
      NET_ERROR(vm, "Malformed DNS question section.");
      return false;
    }
    offset = (size_t) next + 4;
  }

  reserveSlots(vm, 12);
  NewMap(vm, out_slot);
  netMapPutNumber(vm, out_slot, "id", (double) id);
  netMapPutNumber(vm, out_slot, "flags", (double) flags);
  netMapPutNumber(vm, out_slot, "rcode", (double) (flags & 0x000f));
  netMapPutString(vm, out_slot, "rcode_name",
                  dnsRcodeName(flags & 0x000f),
                  (uint32_t) strlen(dnsRcodeName(flags & 0x000f)));
  netMapPutBool(vm, out_slot, "truncated", (flags & 0x0200) != 0);

  static const char* section_names[3] = {"answers", "authorities",
                                         "additionals"};
  for (int section = 0; section < 3; section++) {
    NewList(vm, 8);
    for (uint16_t i = 0; i < counts[section + 1]; i++) {
      char name[512] = "";
      int next = dnsReadName(data, length, offset, name, sizeof(name));
      if (next < 0 || (size_t) next + 10 > length) {
        NET_ERROR(vm, "Malformed DNS resource record.");
        return false;
      }
      offset = (size_t) next;

      uint16_t type = dnsRead16(data + offset);
      uint16_t class_code = dnsRead16(data + offset + 2);
      uint32_t ttl = dnsRead32(data + offset + 4);
      uint16_t rdlength = dnsRead16(data + offset + 8);
      offset += 10;
      if (rdlength > length - offset) {
        NET_ERROR(vm, "Malformed DNS resource record length.");
        return false;
      }

      char value[2048] = "";
      const char* text = dnsRdataToString(vm, data, rdlength, offset, type,
                                          class_code, length, value,
                                          sizeof(value));
      if (text == NULL) {
        NET_ERROR(vm, "Could not decode DNS record data.");
        return false;
      }

      NewMap(vm, 9);
      netMapPutString(vm, 9, "name", name, (uint32_t) strlen(name));
      netMapPutNumber(vm, 9, "type", (double) type);
      netMapPutString(vm, 9, "type_name", dnsTypeName(type),
                      (uint32_t) strlen(dnsTypeName(type)));
      netMapPutNumber(vm, 9, "ttl", (double) ttl);
      netMapPutString(vm, 9, "data", text, (uint32_t) strlen(text));
      ListInsert(vm, 8, -1, 9);
      offset += rdlength;
    }
    setSlotString(vm, 7, section_names[section]);
    MapSet(vm, out_slot, 7, 8);
  }

  return true;
}

/*****************************************************************************/
/* RESOLVER HELPERS                                                            */
/*****************************************************************************/

static bool dnsFirstServer(char* out, size_t size) {
  FILE* file = fopen("/etc/resolv.conf", "r");
  if (file == NULL)
    return false;

  char line[512];
  bool found = false;
  while (fgets(line, sizeof(line), file) != NULL) {
    char* comment = strchr(line, '#');
    if (comment != NULL)
      *comment = '\0';
    char* name = strtok(line, " \t\r\n");
    if (name == NULL || strcmp(name, "nameserver") != 0)
      continue;
    char* address = strtok(NULL, " \t\r\n");
    if (address == NULL)
      continue;
    snprintf(out, size, "%s", address);
    found = true;
    break;
  }
  fclose(file);
  return found;
}

static bool dnsRawQuery(VM* vm, const char* name, uint16_t type,
                        const char* server, int port, int out_slot) {
  char server_buffer[NI_MAXHOST];
  if (server == NULL || server[0] == '\0') {
    if (!dnsFirstServer(server_buffer, sizeof(server_buffer))) {
      NET_ERROR(vm, "Could not find a DNS server in /etc/resolv.conf; "
                   "pass a server explicitly.");
      return false;
    }
    server = server_buffer;
  }

  char port_text[16];
  snprintf(port_text, sizeof(port_text), "%d", port);

  NetAddr address;
  if (!netResolveAddr(vm, server, port_text, AF_UNSPEC, false, &address))
    return false;

  NetBuffer query = {0};
  uint16_t id = (uint16_t) ((NET_GETPID() & 0xffff) ^ (nanotime() & 0xffff));
  uint8_t header[DNS_HEADER_SIZE];
  header[0] = (uint8_t) (id >> 8);
  header[1] = (uint8_t) id;
  header[2] = 0x01; // recursion desired
  header[3] = 0x00;
  header[4] = header[5] = header[7] = header[8] = header[9] = header[10] =
      header[11] = 0;
  header[6] = 0x01; // one question
  if (!netBufferAppend(&query, header, sizeof(header)) ||
      !dnsEncodeName(&query, name)) {
    netBufferFree(&query);
    NET_ERROR(vm, "Invalid DNS name '%s'.", name);
    return false;
  }
  uint8_t question[4] = {(uint8_t) (type >> 8), (uint8_t) type, 0x00, 0x01};
  bool ok = netBufferAppend(&query, question, sizeof(question));
  if (!ok) {
    netBufferFree(&query);
    NET_ERROR(vm, "Out of memory while building the DNS query.");
    return false;
  }

  int fd = (int) socket(address.family, SOCK_DGRAM, IPPROTO_UDP);
  if (fd == NET_INVALID_SOCKET) {
    netBufferFree(&query);
    NET_ERRNO(vm, socket);
    return false;
  }
  netSetTimeout(fd, DNS_TIMEOUT);

  bool answered = false;
  char response[DNS_BUFFER_SIZE];
  for (int attempt = 0; attempt < 2 && !answered; attempt++) {
    NET_SSIZE_T sent = sendto(fd, query.data, (int) query.length, 0,
                              (const struct sockaddr*) &address.addr,
                              address.length);
    if (sent < 0) {
      NET_ERROR(vm, "Could not send DNS query: %s", strerror(errno));
      break;
    }
    if (!netWaitReadable(fd, DNS_TIMEOUT)) {
      if (attempt == 0)
        continue;
      NET_ERROR(vm, "DNS query to '%s' timed out.", server);
      break;
    }
    NetAddr from;
    socklen_t length = sizeof(from.addr);
    NET_SSIZE_T received = recvfrom(fd, response, (int) sizeof(response), 0,
                                    (struct sockaddr*) &from.addr, &length);
    if (received < DNS_HEADER_SIZE) {
      if (attempt == 0)
        continue;
      NET_ERROR(vm, "DNS query to '%s' returned no response.", server);
      break;
    }
    uint16_t response_id = dnsRead16((const uint8_t*) response);
    uint16_t flags = dnsRead16((const uint8_t*) response + 2);
    if (response_id != id || (flags & 0x8000) == 0) {
      if (attempt == 0)
        continue;
      NET_ERROR(vm, "DNS response from '%s' did not match the query.", server);
      break;
    }

    int rcode = flags & 0x000f;
    if (rcode != 0) {
      NET_ERROR(vm, "DNS query failed: %s (%d)", dnsRcodeName(rcode), rcode);
      break;
    }

    answered = dnsParseMessage(vm, (const uint8_t*) response,
                               (size_t) received, out_slot);
    break;
  }

  netBufferFree(&query);
  NET_CLOSE(fd);
  return answered && !VM_HAS_ERROR(vm);
}

static uint16_t dnsTypeArg(VM* vm, int slot, const char** text) {
  VarType type = GetSlotType(vm, slot);
  if (type == vNUMBER) {
    double number = 0;
    if (!ValidateSlotNumber(vm, slot, &number))
      return 0;
    if (number != (double) (int) number || number < 1 || number > 65535) {
      NET_ERROR(vm, "DNS record type must be an integer from 1 to 65535.");
      return 0;
    }
    return (uint16_t) number;
  }
  if (type == vSTRING) {
    if (!ValidateSlotString(vm, slot, text, NULL))
      return 0;
    const char* name = *text;
    if (NET_STRCASECMP(name, "A") == 0) return DNS_TYPE_A;
    if (NET_STRCASECMP(name, "NS") == 0) return DNS_TYPE_NS;
    if (NET_STRCASECMP(name, "CNAME") == 0) return DNS_TYPE_CNAME;
    if (NET_STRCASECMP(name, "SOA") == 0) return DNS_TYPE_SOA;
    if (NET_STRCASECMP(name, "PTR") == 0) return DNS_TYPE_PTR;
    if (NET_STRCASECMP(name, "MX") == 0) return DNS_TYPE_MX;
    if (NET_STRCASECMP(name, "TXT") == 0) return DNS_TYPE_TXT;
    if (NET_STRCASECMP(name, "AAAA") == 0) return DNS_TYPE_AAAA;
    if (NET_STRCASECMP(name, "SRV") == 0) return DNS_TYPE_SRV;
    NET_ERROR(vm, "Unknown DNS record type '%s'.", name);
    return 0;
  }
  NET_ERROR(vm, "DNS record type must be a Number or String.");
  return 0;
}

/*****************************************************************************/
/* MODULE FUNCTIONS                                                            */
/*****************************************************************************/

saynaa_function(_dnsResolve,
                "dns.resolve(host:String, [family:Number]) -> Map",
                "Resolves a hostname using getaddrinfo and returns "
                "{hostname, addresses, family}.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 1, 2))
    return;

  const char* host = NULL;
  if (!ValidateSlotString(vm, 1, &host, NULL))
    return;
  int family = AF_UNSPEC;
  if (argc == 2 && !ValidateSlotInteger(vm, 2, &family))
    return;
  if (family != AF_UNSPEC && family != AF_INET && family != AF_INET6) {
    NET_ERROR(vm, "Family must be AF_INET, AF_INET6 or AF_UNSPEC.");
    return;
  }

  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* result = NULL;
  int status = getaddrinfo(host, NULL, &hints, &result);
  if (status != 0) {
    NET_ERROR(vm, "DNS lookup of '%s' failed: %s", host,
              gai_strerror(status));
    return;
  }

  reserveSlots(vm, 10);
  NewMap(vm, 0);
  netMapPutString(vm, 0, "hostname", host, (uint32_t) strlen(host));
  NewList(vm, 8);
  for (struct addrinfo* entry = result; entry != NULL; entry = entry->ai_next) {
    char address[NI_MAXHOST];
    if (getnameinfo(entry->ai_addr, entry->ai_addrlen, address,
                    sizeof(address), NULL, 0, NI_NUMERICHOST) == 0)
      netListAddString(vm, 8, address, (uint32_t) strlen(address));
  }
  setSlotString(vm, 7, "addresses");
  MapSet(vm, 0, 7, 8);
  netMapPutNumber(vm, 0, "family", (double) family);
  freeaddrinfo(result);
}

saynaa_function(_dnsLookup, "dns.lookup(host:String, [family:Number]) -> List",
                "Returns a list of numeric addresses for a hostname.") {
  int argc = GetArgc(vm);
  const char* host = NULL;
  if (!ValidateSlotString(vm, 1, &host, NULL))
    return;
  int family = AF_UNSPEC;
  if (argc == 2 && !ValidateSlotInteger(vm, 2, &family))
    return;

  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* result = NULL;
  int status = getaddrinfo(host, NULL, &hints, &result);
  if (status != 0) {
    NET_ERROR(vm, "DNS lookup of '%s' failed: %s", host,
              gai_strerror(status));
    return;
  }

  reserveSlots(vm, 8);
  NewList(vm, 0);
  for (struct addrinfo* entry = result; entry != NULL; entry = entry->ai_next) {
    char address[NI_MAXHOST];
    if (getnameinfo(entry->ai_addr, entry->ai_addrlen, address,
                    sizeof(address), NULL, 0, NI_NUMERICHOST) == 0)
      netListAddString(vm, 0, address, (uint32_t) strlen(address));
  }
  freeaddrinfo(result);
}

saynaa_function(_dnsReverse, "dns.reverse(address:String) -> String|Null",
                "Performs a reverse (PTR) lookup and returns the hostname.") {
  const char* address = NULL;
  if (!ValidateSlotString(vm, 1, &address, NULL))
    return;

  struct sockaddr_storage storage;
  socklen_t length = 0;
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_flags = AI_NUMERICHOST;
  struct addrinfo* result = NULL;
  if (getaddrinfo(address, NULL, &hints, &result) != 0 || result == NULL) {
    if (result != NULL)
      freeaddrinfo(result);
    setSlotNull(vm, 0);
    return;
  }
  length = result->ai_addrlen;
  memcpy(&storage, result->ai_addr, length);
  freeaddrinfo(result);

  char host[NI_MAXHOST];
  if (getnameinfo((const struct sockaddr*) &storage, length, host,
                  sizeof(host), NULL, 0, 0) != 0) {
    setSlotNull(vm, 0);
    return;
  }
  setSlotString(vm, 0, host);
}

saynaa_function(_dnsGetServers, "dns.get_servers() -> List",
                "Returns the nameservers listed in /etc/resolv.conf.") {
  FILE* file = fopen("/etc/resolv.conf", "r");
  reserveSlots(vm, 8);
  NewList(vm, 0);
  if (file == NULL)
    return;

  char line[512];
  while (fgets(line, sizeof(line), file) != NULL) {
    char* comment = strchr(line, '#');
    if (comment != NULL)
      *comment = '\0';
    char* name = strtok(line, " \t\r\n");
    if (name == NULL || strcmp(name, "nameserver") != 0)
      continue;
    char* address = strtok(NULL, " \t\r\n");
    if (address != NULL)
      netListAddString(vm, 0, address, (uint32_t) strlen(address));
  }
  fclose(file);
}

saynaa_function(_dnsParse, "dns.parse(data:String) -> Map",
                "Parses a raw DNS response message (binary safe).") {
  const char* data = NULL;
  uint32_t length = 0;
  if (!ValidateSlotString(vm, 1, &data, &length))
    return;
  dnsParseMessage(vm, (const uint8_t*) data, length, 0);
}

saynaa_function(_dnsQuery,
                "dns.query(name:String, type:Number|String, "
                "[server:String], [port:Number]) -> Map",
                "Sends a raw DNS query over UDP and parses the response.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 2, 4))
    return;

  const char* name = NULL;
  const char* type_name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;
  uint16_t type = dnsTypeArg(vm, 2, &type_name);
  if (type == 0)
    return;

  const char* server = NULL;
  if (argc >= 3 && !ValidateSlotString(vm, 3, &server, NULL))
    return;
  int port = 53;
  if (argc >= 4 && !ValidateSlotInteger(vm, 4, &port))
    return;
  if (port <= 0 || port > 65535) {
    NET_ERROR(vm, "DNS server port must be between 1 and 65535.");
    return;
  }

  dnsRawQuery(vm, name, type, server, port, 0);
}

static void dnsRecordsImpl(VM* vm, uint16_t type) {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 1, 2))
    return;

  const char* name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;
  const char* server = NULL;
  if (argc == 2 && !ValidateSlotString(vm, 2, &server, NULL))
    return;

  reserveSlots(vm, 12);
  if (!dnsRawQuery(vm, name, type, server, 53, 5))
    return;

  Map* response = NULL;
  if (!netValidateMap(vm, 5, &response))
    return;

  String* answers_key = newString(vm, "answers");
  vmPushTempRef(vm, &answers_key->_super);
  Var answers = mapGet(response, VAR_OBJ(answers_key));
  vmPopTempRef(vm);
  if (!IS_OBJ_TYPE(answers, OBJ_LIST)) {
    NET_ERROR(vm, "DNS response contained no answers list.");
    return;
  }

  List* list = (List*) AS_OBJ(answers);
  NewList(vm, 0);
  String* data_key = newString(vm, "data");
  vmPushTempRef(vm, &data_key->_super);
  for (uint32_t i = 0; i < list->elements.count; i++) {
    Var entry = list->elements.data[i];
    if (!IS_OBJ_TYPE(entry, OBJ_MAP))
      continue;
    Var data = mapGet((Map*) AS_OBJ(entry), VAR_OBJ(data_key));
    if (IS_UNDEF(data))
      continue;
    vm->fiber->ret[6] = data;
    ListInsert(vm, 0, -1, 6);
  }
  vmPopTempRef(vm);
}

saynaa_function(_dnsA, "dns.a(name:String, [server:String]) -> List",
                "Returns the A (IPv4) records for a name.") {
  dnsRecordsImpl(vm, DNS_TYPE_A);
}

saynaa_function(_dnsAaaa, "dns.aaaa(name:String, [server:String]) -> List",
                "Returns the AAAA (IPv6) records for a name.") {
  dnsRecordsImpl(vm, DNS_TYPE_AAAA);
}

saynaa_function(_dnsMx, "dns.mx(name:String, [server:String]) -> List",
                "Returns the MX records as 'preference host' strings.") {
  dnsRecordsImpl(vm, DNS_TYPE_MX);
}

saynaa_function(_dnsNs, "dns.ns(name:String, [server:String]) -> List",
                "Returns the NS records for a name.") {
  dnsRecordsImpl(vm, DNS_TYPE_NS);
}

saynaa_function(_dnsTxt, "dns.txt(name:String, [server:String]) -> List",
                "Returns the TXT records for a name.") {
  dnsRecordsImpl(vm, DNS_TYPE_TXT);
}

saynaa_function(_dnsCname, "dns.cname(name:String, [server:String]) -> List",
                "Returns the CNAME records for a name.") {
  dnsRecordsImpl(vm, DNS_TYPE_CNAME);
}

/*****************************************************************************/
/* MODULE REGISTER                                                            */
/*****************************************************************************/

static void dnsAddConstant(VM* vm, Handle* module, const char* name,
                           double value) {
  reserveSlots(vm, 2);
  setSlotHandle(vm, 0, module);
  setSlotNumber(vm, 1, value);
  setAttribute(vm, 0, name, 1);
}

void registerModuleDns(VM* vm) {
  Handle* module = NewModule(vm, "dns");

  REGISTER_FN(module, "resolve", _dnsResolve, -1);
  REGISTER_FN(module, "lookup", _dnsLookup, -1);
  REGISTER_FN(module, "reverse", _dnsReverse, 1);
  REGISTER_FN(module, "get_servers", _dnsGetServers, 0);
  REGISTER_FN(module, "parse", _dnsParse, 1);
  REGISTER_FN(module, "query", _dnsQuery, -1);
  REGISTER_FN(module, "a", _dnsA, -1);
  REGISTER_FN(module, "aaaa", _dnsAaaa, -1);
  REGISTER_FN(module, "mx", _dnsMx, -1);
  REGISTER_FN(module, "ns", _dnsNs, -1);
  REGISTER_FN(module, "txt", _dnsTxt, -1);
  REGISTER_FN(module, "cname", _dnsCname, -1);

  dnsAddConstant(vm, module, "A", DNS_TYPE_A);
  dnsAddConstant(vm, module, "NS", DNS_TYPE_NS);
  dnsAddConstant(vm, module, "CNAME", DNS_TYPE_CNAME);
  dnsAddConstant(vm, module, "SOA", DNS_TYPE_SOA);
  dnsAddConstant(vm, module, "PTR", DNS_TYPE_PTR);
  dnsAddConstant(vm, module, "MX", DNS_TYPE_MX);
  dnsAddConstant(vm, module, "TXT", DNS_TYPE_TXT);
  dnsAddConstant(vm, module, "AAAA", DNS_TYPE_AAAA);
  dnsAddConstant(vm, module, "SRV", DNS_TYPE_SRV);
  dnsAddConstant(vm, module, "AF_INET", AF_INET);
  dnsAddConstant(vm, module, "AF_INET6", AF_INET6);

  registerModule(vm, module);
  releaseHandle(vm, module);
}
