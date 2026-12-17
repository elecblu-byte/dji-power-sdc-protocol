-- Wireshark dissector for the DJI Power SDC bus (DUML v1, command set 0x5a)
-- Field meanings are reverse engineered from captures (DJI Power 1000 V2), see README.md.
-- Install: copy into your "Personal Lua Plugins" folder (Help > About Wireshark > Folders),
-- restart Wireshark. pcap files with link type DLT_USER0 (147) are dissected automatically.

local p = Proto("dji_power_sdc", "DJI Power SDC (DUML v1)")

local DEV = {
  [0]="Any",[1]="Camera",[2]="App",[3]="Flight Controller",[4]="Gimbal",[5]="Center Board",
  [6]="Remote Control",[7]="WiFi air",[10]="PC",[11]="Battery",[12]="ESC",[24]="RC battery",[29]="PMU"
}
local CMD5A = { [0x02]="Adapter status", [0x03]="Adapter control", [0x70]="Charger status", [0x71]="Charger settings" }

local f = p.fields
f.sof     = ProtoField.uint8 ("dji_power_sdc.sof", "Start", base.HEX)
f.len     = ProtoField.uint16("dji_power_sdc.len", "Length", base.DEC)
f.ver     = ProtoField.uint8 ("dji_power_sdc.ver", "Version", base.DEC)
f.crc8    = ProtoField.uint8 ("dji_power_sdc.crc8", "Header CRC8", base.HEX)
f.src     = ProtoField.uint8 ("dji_power_sdc.src", "Sender", base.HEX)
f.src_t   = ProtoField.uint8 ("dji_power_sdc.src_type", "Sender type", base.DEC, DEV)
f.src_i   = ProtoField.uint8 ("dji_power_sdc.src_idx", "Sender index", base.DEC)
f.dst     = ProtoField.uint8 ("dji_power_sdc.dst", "Receiver", base.HEX)
f.dst_t   = ProtoField.uint8 ("dji_power_sdc.dst_type", "Receiver type", base.DEC, DEV)
f.dst_i   = ProtoField.uint8 ("dji_power_sdc.dst_idx", "Receiver index", base.DEC)
f.seq     = ProtoField.uint16("dji_power_sdc.seq", "Sequence", base.DEC)
f.attr    = ProtoField.uint8 ("dji_power_sdc.attr", "Attributes", base.HEX)
f.isresp  = ProtoField.bool  ("dji_power_sdc.is_response", "Is response", 8, nil, 0x80)
f.cset    = ProtoField.uint8 ("dji_power_sdc.cmdset", "Command set", base.HEX)
f.cid     = ProtoField.uint8 ("dji_power_sdc.cmd", "Command", base.HEX)
f.payload = ProtoField.bytes ("dji_power_sdc.payload", "Payload")
f.crc16   = ProtoField.uint16("dji_power_sdc.crc16", "CRC16", base.HEX)

-- 0x5a / 0x02 response (car adapter -> station)
f.ret     = ProtoField.uint8 ("dji_power_sdc.ret", "Return code", base.DEC)
f.u_out   = ProtoField.float ("dji_power_sdc.u_out", "U output [V]")
f.i_out   = ProtoField.float ("dji_power_sdc.i_out", "I output [A]")
f.u_in    = ProtoField.float ("dji_power_sdc.u_in", "U input [V]")
f.i_in    = ProtoField.float ("dji_power_sdc.i_in", "I input [A]")
f.active  = ProtoField.uint8 ("dji_power_sdc.active", "Active", base.DEC)
f.p_w     = ProtoField.uint8 ("dji_power_sdc.p_w", "Power ~[W]", base.DEC)
f.temp    = ProtoField.float ("dji_power_sdc.temp", "Temperature [°C]")
f.u_port  = ProtoField.float ("dji_power_sdc.u_port", "U Port [V]")
f.unk750  = ProtoField.uint16("dji_power_sdc.unk_750", "Unknown (~750, limit?)", base.DEC)

-- 0x5a / 0x03 request (station -> car adapter)
f.mode    = ProtoField.uint8 ("dji_power_sdc.mode", "Mode? (always 1 so far)", base.DEC)
f.u_bat   = ProtoField.float ("dji_power_sdc.u_bat", "U station battery [V]")
f.i_bat   = ProtoField.float ("dji_power_sdc.i_bat", "I station battery [A] (+ charge / - discharge)")
f.en1     = ProtoField.uint8 ("dji_power_sdc.enable1", "Enable 1 (converter on)", base.DEC)
f.en2     = ProtoField.uint8 ("dji_power_sdc.enable2", "Enable 2 (charge)", base.DEC)
f.ramp    = ProtoField.uint8 ("dji_power_sdc.ramp", "Soft-start ramp [%]", base.DEC)

-- 0x5a / 0x70 + 0x71 (1 kW Super Fast Car Charger)
f.ch_en   = ProtoField.uint8 ("dji_power_sdc.charger_enable", "Charger/SDC enable", base.DEC)
f.p_w16   = ProtoField.uint16("dji_power_sdc.power", "Power [W]", base.DEC)
f.pmax    = ProtoField.uint16("dji_power_sdc.p_rated", "Rated power [W]", base.DEC)
f.u12     = ProtoField.float ("dji_power_sdc.u_12v", "U 12 V battery [V]")
f.cmode   = ProtoField.uint8 ("dji_power_sdc.charger_mode", "Mode (1 = station->12V, 3 = 12V->station)", base.DEC)
f.p_set   = ProtoField.uint16("dji_power_sdc.p_set", "Power setpoint [W]", base.DEC)
f.p_set2  = ProtoField.uint16("dji_power_sdc.p_set2", "Power value 2 [W]", base.DEC)
f.u_set_a = ProtoField.float ("dji_power_sdc.u_set_a", "Voltage A [V]")
f.u_set_b = ProtoField.float ("dji_power_sdc.u_set_b", "Target voltage 12 V side [V]")

local function u16(b, o) return b:range(o, 2):le_uint() end

function p.dissector(buf, pinfo, tree)
  if buf:len() < 13 or buf(0,1):uint() ~= 0x55 then return 0 end
  pinfo.cols.protocol = "DJI SDC"
  local t = tree:add(p, buf(), "DJI Power SDC (DUML v1)")
  local lv = buf(1,2):le_uint()
  t:add(f.sof, buf(0,1))
  t:add(f.len, buf(1,2), lv % 1024)
  t:add(f.ver, buf(1,2), math.floor(lv / 1024))
  t:add(f.crc8, buf(3,1))
  local s, d = buf(4,1):uint(), buf(5,1):uint()
  local st = t:add(f.src, buf(4,1))
  st:add(f.src_t, buf(4,1), s % 32); st:add(f.src_i, buf(4,1), math.floor(s / 32))
  local dt = t:add(f.dst, buf(5,1))
  dt:add(f.dst_t, buf(5,1), d % 32); dt:add(f.dst_i, buf(5,1), math.floor(d / 32))
  t:add_le(f.seq, buf(6,2))
  local at = t:add(f.attr, buf(8,1)); at:add(f.isresp, buf(8,1))
  local resp = buf(8,1):uint() >= 0x80
  local cs, cid = buf(9,1):uint(), buf(10,1):uint()
  t:add(f.cset, buf(9,1)); t:add(f.cid, buf(10,1))
  local plen = buf:len() - 13
  local pl = buf(11, plen)
  local pt = t:add(f.payload, pl)
  t:add_le(f.crc16, buf(buf:len()-2, 2))

  local name = (cs == 0x5a and CMD5A[cid]) or string.format("Set 0x%02x Cmd 0x%02x", cs, cid)
  pinfo.cols.info = string.format("%02x->%02x %s %s", s, d, name, resp and "(response)" or "(request)")

  if cs == 0x5a and cid == 0x02 and resp and plen >= 27 then
    pt:add(f.ret, pl:range(0,1))
    pt:add(f.u_out, pl:range(5,2), u16(pl,5)/100)
    pt:add(f.i_out, pl:range(7,2), u16(pl,7)/100)
    pt:add(f.u_in,  pl:range(9,2), u16(pl,9)/100)
    pt:add(f.i_in,  pl:range(11,2), u16(pl,11)/100)
    pt:add(f.active, pl:range(14,1))
    pt:add(f.p_w,   pl:range(15,1))
    pt:add(f.temp,  pl:range(17,2), u16(pl,17)/10)
    pt:add(f.u_port, pl:range(19,2), u16(pl,19)/100)
    pt:add(f.unk750, pl:range(25,2), u16(pl,25))
    pinfo.cols.info:append(string.format("  In %.2fV %.2fA  Out %.2fV %.2fA  %.1f°C",
      u16(pl,9)/100, u16(pl,11)/100, u16(pl,5)/100, u16(pl,7)/100, u16(pl,17)/10))
  elseif cs == 0x5a and cid == 0x03 and not resp and plen >= 10 then
    pt:add(f.mode, pl:range(0,1))
    pt:add(f.u_bat, pl:range(1,2), u16(pl,1)/100)
    pt:add(f.i_bat, pl:range(3,2), pl:range(3,2):le_int()/100)
    pt:add(f.en1, pl:range(5,1)); pt:add(f.en2, pl:range(6,1))
    pt:add(f.ramp, pl:range(8,1))
    pinfo.cols.info:append(string.format("  Batt %.2fV %+.2fA  Enable %d/%d  Ramp %d%%",
      u16(pl,1)/100, pl:range(3,2):le_int()/100, pl:range(5,1):uint(), pl:range(6,1):uint(), pl:range(8,1):uint()))
  elseif cs == 0x5a and cid == 0x70 and not resp and plen >= 5 then
    pt:add(f.ch_en, pl:range(0,1))
    pt:add(f.u_bat, pl:range(1,2), u16(pl,1)/100)
    pt:add(f.i_bat, pl:range(3,2), pl:range(3,2):le_int()/100)
    pinfo.cols.info:append(string.format("  Enable %d  Batt %.2fV %+.2fA",
      pl:range(0,1):uint(), u16(pl,1)/100, pl:range(3,2):le_int()/100))
  elseif cs == 0x5a and cid == 0x70 and resp and plen >= 54 then
    pt:add(f.u_out, pl:range(5,2), u16(pl,5)/100)
    pt:add(f.i_out, pl:range(9,2), pl:range(9,2):le_int()/100)
    pt:add(f.u_in,  pl:range(15,2), u16(pl,15)/100)
    pt:add(f.i_in,  pl:range(17,2), pl:range(17,2):le_int()/100)
    pt:add(f.p_w16, pl:range(21,2), u16(pl,21))
    pt:add(f.temp,  pl:range(31,2), u16(pl,31)/10)
    pt:add(f.pmax,  pl:range(48,2), u16(pl,48))
    pt:add(f.u12,   pl:range(51,2), u16(pl,51)/100)
    pinfo.cols.info:append(string.format("  Out %.2fV %.2fA  In %.2fV %.2fA  %dW  %.1f°C",
      u16(pl,5)/100, pl:range(9,2):le_int()/100, u16(pl,15)/100, pl:range(17,2):le_int()/100, u16(pl,21), u16(pl,31)/10))
  elseif cs == 0x5a and cid == 0x71 and plen >= 17 then
    local q = pl
    if resp then pt:add(f.ret, pl:range(0,1)); q = pl:range(1, plen-1) end
    pt:add(f.cmode, q:range(0,1))
    pt:add(f.p_set, q:range(4,2), u16(q,4))
    pt:add(f.p_set2, q:range(8,2), u16(q,8))
    pt:add(f.u_set_a, q:range(10,2), u16(q,10)/1000)
    pt:add(f.u_set_b, q:range(12,2), u16(q,12)/1000)
    pinfo.cols.info:append(string.format("  Mode %d  P %dW/%dW  U %.2fV/%.2fV",
      q:range(0,1):uint(), u16(q,4), u16(q,8), u16(q,10)/1000, u16(q,12)/1000))
  end
  return buf:len()
end

local USER0 = (wtap_encaps and wtap_encaps.USER0) or (wtap and wtap.USER0) or 45
DissectorTable.get("wtap_encap"):add(USER0, p)
