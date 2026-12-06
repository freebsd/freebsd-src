--
-- SPDX-License-Identifier: BSD-2-Clause
--
-- Copyright (c) 2026 Baptiste Daroussin <bapt@FreeBSD.org>
--
-- Build the LC_CTYPE source shared by every UTF-8 locale from the Unicode
-- character database and the UTF-8 charmap.
--
-- usage: flua utf8-rollup.lua <unidir>
--

local function die(fmt, ...)
	io.stderr:write(string.format(fmt, ...) .. "\n")
	os.exit(1)
end

local function readfile(path)
	local f, err = io.open(path, "r")
	if f == nil then
		die("%s", err)
	end
	local data = f:read("a")
	f:close()
	return data
end

-- Decode a string of \xNN escapes holding one UTF-8 encoded character and
-- return its code point, or nil if the value is malformed.
local function utf8esc_decode(s)
	local i = 1
	local function nextbyte()
		if s:sub(i, i + 1) ~= "\\x" then
			return nil
		end
		local b = tonumber(s:sub(i + 2, i + 3), 16)
		if b == nil then
			return nil
		end
		i = i + 4
		return b
	end

	local b = nextbyte()
	if b == nil then
		return nil
	end
	local cp, len
	if b < 0x80 then
		cp, len = b, 1
	elseif b < 0xe0 then
		cp, len = b - 0xc0, 2
	elseif b < 0xf0 then
		cp, len = b - 0xe0, 3
	elseif b < 0xf8 then
		cp, len = b - 0xf0, 4
	else
		return nil
	end
	for _ = 2, len do
		local c = nextbyte()
		if c == nil or c < 0x80 or c >= 0xc0 then
			return nil
		end
		cp = cp * 64 + (c - 0x80)
	end
	-- The UTF-32BE representation of this code point is the byte order
	-- mark, and the reference tables do not name it.
	if cp == 0xfeff then
		return nil
	end
	return cp
end

-- Read a POSIX charmap and return a table indexed by code point whose
-- entries hold the character name ("<NAME>").  When several names map to
-- the same code point the last one wins.
local function load_charmap(path)
	local names = {}
	local data = readfile(path)
	local incharmap = false

	for line in data:gmatch("([^\n]*)\n") do
		line = line:gsub("\r", "")
		if line ~= "" and line:sub(1, 1) ~= "#" then
			if line == "CHARMAP" then
				incharmap = true
			elseif incharmap then
				if line == "END CHARMAP" then
					break
				end
				if line:sub(1, 1) == "<" then
					local gt = line:find(">", 1, true)
					if gt ~= nil and gt > 1 and
					    not line:sub(1, gt):find("%s") then
						local cp = utf8esc_decode(
						    line:sub(gt + 1):gsub("^%s+", ""))
						if cp ~= nil then
							names[cp] = line:sub(1, gt)
						end
					end
				end
			end
		end
	end
	return names
end

local category_names = {
	"alpha", "cntrl", "digit", "graph", "lower",
	"punct", "space", "tolower", "toupper", "upper"
}

local function categorize(gc)
	if gc:sub(1, 2) == "Lu" then
		return "upper"
	elseif gc:sub(1, 2) == "Ll" then
		return "lower"
	elseif gc:sub(1, 2) == "Nd" then
		return "digit"
	elseif gc:sub(1, 1) == "L" then
		return "alpha"
	elseif gc:sub(1, 1) == "P" then
		return "punct"
	elseif gc:sub(1, 2) == "Co" or gc:sub(1, 1) == "M" or
	    gc:sub(1, 1) == "N" or gc:sub(1, 1) == "S" then
		return "graph"
	elseif gc:sub(1, 1) == "C" then
		return "cntrl"
	elseif gc:sub(1, 1) == "Z" then
		return "space"
	end
	return nil
end

local function has_suffix(s, suffix)
	return #s >= #suffix and s:sub(-#suffix) == suffix
end

local function write_category(out, name, list, names)
	if #list == 0 then
		return
	end
	table.sort(list, function(a, b) return a.cp < b.cp end)
	out:write(name, "\t")
	local first = true
	local inrange = false
	for _, e in ipairs(list) do
		if first then
			first = false
		elseif inrange then
			if not e.last then
				die("broken range end at U+%04X", e.cp)
			end
			out:write(";...;")
			inrange = false
		else
			out:write(";/\n\t")
		end
		if name == "tolower" or name == "toupper" then
			out:write(string.format("(%s,%s)", names[e.cp],
			    names[e.map] or ""))
		else
			if e.first then
				inrange = true
			end
			out:write(names[e.cp])
		end
	end
	out:write("\n")
end

local function main()
	local unidir = arg[1]
	if unidir == nil then
		die("usage: flua utf8-rollup.lua <unidir>")
	end

	local names = load_charmap(unidir .. "/posix/UTF-8.cm")

	local cats = {}
	for _, name in ipairs(category_names) do
		cats[name] = {}
	end

	local data = readfile(unidir .. "/UnicodeData.txt")
	for line in data:gmatch("([^\n]*)\n") do
		local f = {}
		local p = 1
		for k = 1, 15 do
			local q = line:find(";", p, true)
			if q == nil then
				f[k] = line:sub(p)
				break
			end
			f[k] = line:sub(p, q - 1)
			p = q + 1
		end
		local cp = tonumber(f[1], 16)
		if cp ~= nil and names[cp] ~= nil then
			local cat = categorize(f[3] or "")
			if cat ~= nil then
				table.insert(cats[cat], {
					cp = cp,
					first = has_suffix(f[2], "First>"),
					last = has_suffix(f[2], "Last>"),
				})
			end
			if f[13] ~= nil and f[13] ~= "" then
				table.insert(cats.toupper, {
					cp = cp, map = tonumber(f[13], 16),
				})
			elseif f[14] ~= nil and f[14] ~= "" then
				table.insert(cats.tolower, {
					cp = cp, map = tonumber(f[14], 16),
				})
			end
		end
	end

	local path = unidir .. "/posix/xx_Comm_C.UTF-8.src"
	local out, err = io.open(path, "w")
	if out == nil then
		die("%s", err)
	end
	out:write("# Warning: Do not edit. This file is automatically generated from the\n",
	    "# tools in /usr/src/tools/tools/locale. The data is obtained from the\n",
	    "# CLDR project, obtained from http://cldr.unicode.org/\n",
	    "# -----------------------------------------------------------------------------\n",
	    "\ncomment_char *\nescape_char /\n\nLC_CTYPE\n")
	for _, name in ipairs(category_names) do
		write_category(out, name, cats[name], names)
	end
	out:write("\nEND LC_CTYPE\n")
	out:close()
end

main()
