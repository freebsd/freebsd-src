--
-- SPDX-License-Identifier: BSD-2-Clause
--
-- Copyright 2009 Edwin Groothuis <edwin@FreeBSD.org>
-- Copyright 2015 John Marino <draco@marino.st>
-- Copyright 2020 Hiroki Sato <hrs@FreeBSD.org>
-- Copyright (c) 2026 Baptiste Daroussin <bapt@FreeBSD.org>
--
-- Generate locale source files from the CLDR POSIX sources.
--
-- usage: flua cldr2def.lua --unidir=<unidir> --etc=<etcdir>
--          --locales=<locales> --type=<type>
--

local hash = require("hash")
local lfs = require("lfs")

local DEFENCODING = "UTF-8"

local UNIDIR, ETCDIR, LOCALES, TYPE
local CLDR_VERSION

local LANGUAGES = {}
local ALTMONTHS = {}
local UTF8MAP = {}
local VALUES = {}
local HASHTABLE = {}
local HASHES = {}
local KEYS = {}
local KEYTYPE = {}
local CB_L, CB_C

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

local function exists(path)
	return lfs.attributes(path, "mode") == "file"
end

-- Iterate over lines, keeping their trailing newline when present.
local function each_line(data)
	local pos = 1
	return function()
		if pos > #data then
			return nil
		end
		local nl = data:find("\n", pos, true)
		if nl == nil then
			local l = data:sub(pos)
			pos = #data + 1
			return l
		end
		local l = data:sub(pos, nl)
		pos = nl + 1
		return l
	end
end

-- Split on a plain separator, dropping trailing empty fields like Perl.
local function split(s, sep)
	local out = {}
	if s == "" then
		return out
	end
	local pos = 1
	while true do
		local i = s:find(sep, pos, true)
		if i == nil then
			out[#out + 1] = s:sub(pos)
			break
		end
		out[#out + 1] = s:sub(pos, i - 1)
		pos = i + #sep
	end
	while #out > 0 and out[#out] == "" do
		out[#out] = nil
	end
	return out
end

local function sorted_keys(t)
	local keys = {}
	for k in pairs(t) do
		keys[#keys + 1] = k
	end
	table.sort(keys)
	return keys
end

local function sha256hex(s)
	return hash.sha256(s):hexdigest()
end

local function get_utfmap(path)
	local db = {}
	local incharmap = false
	for line in each_line(readfile(path)) do
		line = line:gsub("\n", ""):gsub("\r", "")
		if line ~= "" and line:sub(1, 1) ~= "#" then
			if line == "CHARMAP" then
				incharmap = true
			elseif incharmap then
				if line == "END CHARMAP" then
					break
				end
				local k, v = line:match("^<([^%s]+)>%s+(.*)")
				if k ~= nil then
					db[k] = v:gsub("\\x", "")
				end
			end
		end
	end
	return db
end

local function get_languages()
	for loc in LOCALES:gmatch("%S+") do
		local p = split(loc, "_")
		local l, f, c
		if #p == 3 then
			l, f, c = p[1], p[2], p[3]
		else
			l, f, c = p[1], "x", p[2]
		end
		LANGUAGES[l] = LANGUAGES[l] or {}
		LANGUAGES[l][f] = LANGUAGES[l][f] or { data = {} }
		LANGUAGES[l][f].data[c] = LANGUAGES[l][f].data[c] or {}
		LANGUAGES[l][f].data[c][DEFENCODING] = nil
	end

	local path = ETCDIR .. "/alternativemonths.conf"
	for line in each_line(readfile(path)) do
		line = line:gsub("\n", "")
		if line ~= "" and line:sub(1, 1) ~= "#" then
			local l, c, m = line:match("^([^\t]*)\t([^\t]*)\t(.*)$")
			if l ~= nil then
				ALTMONTHS[l] = ALTMONTHS[l] or {}
				ALTMONTHS[l][c] = m
			end
		end
	end
end

local function set_keys(t)
	KEYS = {}
	KEYTYPE = {}
	local i = 1
	while i <= #t do
		KEYS[#KEYS + 1] = t[i]
		KEYTYPE[t[i]] = t[i + 1]
		i = i + 2
	end
end

local function hash_add(h, file)
	if HASHTABLE[h] == nil then
		HASHES[#HASHES + 1] = h
		HASHTABLE[h] = {}
	end
	HASHTABLE[h][file] = true
end

local function callback_ampm(s)
	local nl = CB_L .. "_" .. CB_C

	if nl == "ru_RU" then
		s = "дп;пп"
	end
	return s
end

local function callback_cformat(s)
	local nl = CB_L .. "_" .. CB_C

	if nl == "ko_KR" then
		s = s:gsub("(> )(%%p)", "%1%%A %2")
	end
	s = s:gsub("%.,", ".")
	s = s:gsub(" %%Z", "")
	s = s:gsub(" %%z", "")
	s = s:gsub('^"%%e%.', "%%A %%e")
	s = s:gsub('^"(%%B %%e, )', '"%%A, %1')
	s = s:gsub('^"(%%e %%B )', '"%%A %1')
	return s
end

local function callback_dformat(s)
	s = s:gsub("(%%m<SOLIDUS>)%%e", "%1%%d")
	s = s:gsub("(%%m[-.])%%e", "%1%%d")
	s = s:gsub("%%e(<SOLIDUS>%%m)", "%%d%1")
	s = s:gsub("%%e([-.]%%m)", "%%d%1")
	return s
end

local function callback_dtformat(s)
	local nl = CB_L .. "_" .. CB_C

	if nl == "ja_JP" then
		s = s:gsub("(> )(%%H)", "%1%%A %2")
	elseif nl == "ko_KR" or nl == "zh_CN" or nl == "zh_TW" then
		if nl ~= "ko_KR" then
			s = s:gsub("%%m", "%%_m")
		end
		s = s:gsub("(> )(%%p)", "%1%%A %2")
	end
	s = s:gsub("%.,", ".")
	s = s:gsub('^"%%e%.', "%%A %%e")
	s = s:gsub('^"(%%B %%e, )', '"%%A, %1')
	s = s:gsub('^"(%%e %%B )', '"%%A %1')
	return s
end

local function callback_mdorder(s)
	if s == nil then
		return nil
	end
	s = s:gsub("[^dem]", "")
	s = s:gsub("e", "d")
	return s
end

local function callback_altmon(s)
	local alt = ALTMONTHS[CB_L] and ALTMONTHS[CB_L][CB_C]
	if alt ~= nil then
		local cleaned = {}
		for _, m in ipairs(split(alt, ";")) do
			m = m:gsub("^%s+", ""):gsub("%s+$", "")
			cleaned[#cleaned + 1] = m
		end
		return table.concat(cleaned, ";")
	end
	return s
end

local function callback_abmon(s)
	local nl = CB_L .. "_" .. CB_C

	if nl == "ja_JP" or nl == "ko_KR" or nl == "zh_CN" or
	    nl == "zh_HK" or nl == "zh_TW" then
		local cleaned = {}
		local digits = {
			two = true, three = true, four = true, five = true,
			six = true, seven = true, eight = true, nine = true,
		}
		for _, m in ipairs(split(s, ";")) do
			local tok = m:match('^"<([a-z]+)>')
			local pad = false
			if tok ~= nil and digits[tok] then
				pad = true
			elseif tok == "one" then
				local sub = m:match('^"<one><([a-z]+)>')
				if sub ~= "zero" and sub ~= "one" and
				    sub ~= "two" then
					pad = true
				end
			end
			if pad then
				m = m:gsub('^"', '"<space>')
			end
			cleaned[#cleaned + 1] = m
		end
		return table.concat(cleaned, ";")
	end
	return s
end

local CALLBACKS = {
	mdorder = callback_mdorder,
	altmon = callback_altmon,
	cformat = callback_cformat,
	dformat = callback_dformat,
	dtformat = callback_dtformat,
	cbabmon = callback_abmon,
	cbampm = callback_ampm,
}

local DESC = {
	-- numericdef
	decimal_point = "decimal_point",
	thousands_sep = "thousands_sep",
	grouping = "grouping",

	-- monetdef
	int_curr_symbol = "int_curr_symbol (last character always SPACE)",
	currency_symbol = "currency_symbol",
	mon_decimal_point = "mon_decimal_point",
	mon_thousands_sep = "mon_thousands_sep",
	mon_grouping = "mon_grouping",
	positive_sign = "positive_sign",
	negative_sign = "negative_sign",
	int_frac_digits = "int_frac_digits",
	frac_digits = "frac_digits",
	p_cs_precedes = "p_cs_precedes",
	p_sep_by_space = "p_sep_by_space",
	n_cs_precedes = "n_cs_precedes",
	n_sep_by_space = "n_sep_by_space",
	p_sign_posn = "p_sign_posn",
	n_sign_posn = "n_sign_posn",
	int_p_cs_precedes = "int_p_cs_precedes",
	int_n_cs_precedes = "int_n_cs_precedes",
	int_p_sep_by_space = "int_p_sep_by_space",
	int_n_sep_by_space = "int_n_sep_by_space",
	int_p_sign_posn = "int_p_sign_posn",
	int_n_sign_posn = "int_n_sign_posn",

	-- msgdef
	yesexpr = "yesexpr",
	noexpr = "noexpr",
	yesstr = "yesstr",
	nostr = "nostr",

	-- timedef
	abmon = "Short month names",
	mon = "Long month names (as in a date)",
	abday = "Short weekday names",
	day = "Long weekday names",
	t_fmt = "X_fmt",
	d_fmt = "x_fmt",
	c_fmt = "c_fmt",
	am_pm = "AM/PM",
	d_t_fmt = "date_fmt",
	altmon = "Long month names (without case ending)",
	md_order = "md_order",
	t_fmt_ampm = "ampm_fmt",
}

local FILESNAMES = {
	monetdef = "LC_MONETARY",
	timedef = "LC_TIME",
	msgdef = "LC_MESSAGES",
	numericdef = "LC_NUMERIC",
	colldef = "LC_COLLATE",
	ctypedef = "LC_CTYPE",
}

local function decodecldr(s)
	local v = UTF8MAP[s]
	if v == nil then
		die("Cannot convert %s (charmap)", s)
	end
	v = v:gsub("^0+", "")
	if #v % 2 == 1 then
		v = "0" .. v
	end
	local n = #v
	if n == 2 then
		return string.char(tonumber(v:sub(1, 2), 16))
	elseif n == 4 then
		return string.char(tonumber(v:sub(1, 2), 16),
		    tonumber(v:sub(3, 4), 16))
	elseif n == 6 then
		return string.char(tonumber(v:sub(1, 2), 16),
		    tonumber(v:sub(3, 4), 16),
		    tonumber(v:sub(5, 6), 16))
	end
	die("Cannot convert %s (length = %d)", s, n)
end

local function basefile(l, f, c)
	return l .. (f ~= "x" and ("_" .. f) or "") ..
	    (c ~= "x" and ("_" .. c) or "")
end

local function transform_ctypes()
	-- Add the C.UTF-8
	LANGUAGES["C"] = LANGUAGES["C"] or {}
	LANGUAGES["C"]["x"] = LANGUAGES["C"]["x"] or { data = {} }
	LANGUAGES["C"]["x"].data["x"] = {}

	for _, l in ipairs(sorted_keys(LANGUAGES)) do
	for _, f in ipairs(sorted_keys(LANGUAGES[l])) do
	for _, c in ipairs(sorted_keys(LANGUAGES[l][f].data)) do
		local lang = LANGUAGES[l][f]
		lang.data[c][DEFENCODING] = 0
		local file = basefile(l, f, c)

		local filename = UNIDIR .. "/posix/xx_Comm_C.UTF-8.src"
		if not exists(filename) then
			io.stderr:write("Cannot open " .. filename .. "\n")
		else
			io.write("Reading from " .. filename .. " for " ..
			    l .. "_" .. f .. "_" .. c .. "\n")
			lang.data[c][DEFENCODING] = 1
			local lines = {}
			for line in each_line(readfile(filename)) do
				lines[#lines + 1] = line
			end
			local shex = sha256hex(table.concat(lines, "\n"))
			lang.data[c][DEFENCODING] = shex
			hash_add(shex, l .. "_" .. f .. "_" .. c .. "." ..
			    DEFENCODING)
			local out = assert(io.open(TYPE .. ".draft/" .. file ..
			    "." .. DEFENCODING .. ".src", "w"))
			out:write(table.concat(lines))
			out:close()
		end
	end
	end
	end
end

local function transform_collation()
	CLDR_VERSION = readfile(UNIDIR .. "/cldr-version"):gsub("%s*$", "")

	for _, l in ipairs(sorted_keys(LANGUAGES)) do
	for _, f in ipairs(sorted_keys(LANGUAGES[l])) do
	for _, c in ipairs(sorted_keys(LANGUAGES[l][f].data)) do
		local lang = LANGUAGES[l][f]
		lang.data[c][DEFENCODING] = 0
		local file = basefile(l, f, c)

		local filename = UNIDIR .. "/posix/" .. file .. "." ..
		    DEFENCODING .. ".src"
		if not exists(filename) then
			io.stderr:write("Cannot open " .. file .. "." ..
			    DEFENCODING .. ".src or fallback\n")
		else
			io.write("Reading from " .. filename .. " for " ..
			    l .. "_" .. f .. "_" .. c .. "\n")
			lang.data[c][DEFENCODING] = 1
			local lines = {}
			local incollate = false
			for line in each_line(readfile(filename)) do
				local plain = line:gsub("\n$", "")
				if plain:match("^comment_char%s") or
				    plain:match("^escape_char%s") then
					lines[#lines + 1] = line
				end
				if plain:match("^LC_COLLATE") then
					incollate = true
				end
				if incollate then
					lines[#lines + 1] = line:gsub("[ ]+", " ")
				end
				if plain:match("^END LC_COLLATE") then
					incollate = false
				end
			end
			local shex = sha256hex(table.concat(lines, "\n"))
			lang.data[c][DEFENCODING] = shex
			hash_add(shex, l .. "_" .. f .. "_" .. c .. "." ..
			    DEFENCODING)
			local out = assert(io.open(TYPE .. ".draft/" .. file ..
			    "." .. DEFENCODING .. ".src", "w"))
			out:write("# Warning: Do not edit. This file is automatically extracted from the\n",
			    "# tools in /usr/src/tools/tools/locale. The data is obtained from the\n",
			    "# CLDR project, obtained from http://cldr.unicode.org/\n",
			    "# -----------------------------------------------------------------------------\n")
			out:write(table.concat(lines))
			out:close()
		end
	end
	end
	end
end

local function get_fields()
	for _, l in ipairs(sorted_keys(LANGUAGES)) do
	for _, f in ipairs(sorted_keys(LANGUAGES[l])) do
	for _, c in ipairs(sorted_keys(LANGUAGES[l][f].data)) do
		local lang = LANGUAGES[l][f]
		lang.data[c][DEFENCODING] = 0
		local file = basefile(l, f, c)

		local filename = UNIDIR .. "/posix/" .. file .. "." ..
		    DEFENCODING .. ".src"
		if not exists(filename) then
			io.stderr:write("Cannot open " .. file .. "." ..
			    DEFENCODING .. ".src or fallback\n")
		else
			io.write("Reading from " .. filename .. " for " ..
			    l .. "_" .. f .. "_" .. c .. "\n")
			lang.data[c][DEFENCODING] = 1
			local lines = {}
			for line in each_line(readfile(filename)) do
				lines[#lines + 1] = line:gsub("\r", ""):gsub("\n$", "")
			end
			local cont = false
			for _, k in ipairs(KEYS) do
				for i = 1, #lines do
					local line = lines[i]
					if cont or line:find("^" .. k .. "%s") then
						if cont then
							line = line:gsub("^%s+", "")
						else
							line = line:gsub("^" .. k ..
							    "%s+", "")
						end
						lines[i] = line
						VALUES[l] = VALUES[l] or {}
						VALUES[l][f] = VALUES[l][f] or {}
						VALUES[l][f][c] = VALUES[l][f][c] or {}
						local vc = VALUES[l][f][c]
						if vc[k] == nil then
							vc[k] = ""
						end
						cont = line:sub(-1) == "/"
						if cont then
							line = line:sub(1, -2)
						end
						vc[k] = vc[k] .. line
						if not cont then
							break
						end
					end
				end
			end
		end
	end
	end
	end
end

local function print_fields()
	for _, l in ipairs(sorted_keys(LANGUAGES)) do
	for _, f in ipairs(sorted_keys(LANGUAGES[l])) do
	for _, c in ipairs(sorted_keys(LANGUAGES[l][f].data)) do
		local lang = LANGUAGES[l][f]
		if lang.data[c][DEFENCODING] == 0 then
			io.write("Skipping " .. l .. "_" ..
			    (f == "x" and "" or (f .. "_")) .. c ..
			    " - not read\n")
		else
			local file = basefile(l, f, c)
			io.write("Writing to " .. file .. " in " .. DEFENCODING .. "\n")

			local out = assert(io.open(TYPE .. ".draft/" .. file ..
			    "." .. DEFENCODING .. ".new", "w"))
			out:write("# Warning: Do not edit. This file is automatically generated from the\n",
			    "# tools in /usr/src/tools/tools/locale. The data is obtained from the\n",
			    "# CLDR project, obtained from http://cldr.unicode.org/\n",
			    "# -----------------------------------------------------------------------------\n")
			local output = ""

			for _, k in ipairs(KEYS) do
				local g = KEYTYPE[k]

				if DESC[k] == nil then
					die("Unknown %s in %%DESC", k)
				end
				output = output .. "#\n# " .. DESC[k] .. "\n"

				-- Callback function
				if g:sub(1, 1) == "<" then
					CB_C = c
					CB_L = l
					local a = split(g:sub(2), "<")
					local vc = VALUES[l][f][c]
					local rv = CALLBACKS[a[1]](vc[a[2]])
					vc[k] = rv
					g = a[3]
					CB_C, CB_L = nil, nil
				end

				local v = VALUES[l][f][c][k]
				if v == nil then
					v = "undef"
				end

				if g == "i" or g == "ai" then
					output = output .. v .. "\n"
				elseif g == "s" then
					v = v:gsub('^"', ""):gsub('"$', "")
					while true do
						local p1, cm, p3 = v:match("^(.-)<(.-)>(.*)")
						if p1 == nil then
							break
						end
						v = p1 .. decodecldr(cm) .. p3
					end
					output = output .. v .. "\n"
				elseif g == "as" then
					for _, vv in ipairs(split(v, ";")) do
						local val = vv:gsub('^"', ""):gsub('"$', "")
						while true do
							local p1, cm, p3 =
							    val:match("^(.-)<(.-)>(.*)")
							if p1 == nil then
								break
							end
							val = p1 .. decodecldr(cm) .. p3
						end
						output = output .. val .. "\n"
					end
				else
					die("%s is '%s'", k, g)
				end
			end

			lang.data[c][DEFENCODING] = sha256hex(output)
			hash_add(sha256hex(output), l .. "_" .. f .. "_" .. c ..
			    "." .. DEFENCODING)
			out:write(output, "# EOF\n")
			out:close()

			os.rename(TYPE .. ".draft/" .. file .. "." .. DEFENCODING ..
			    ".new", TYPE .. ".draft/" .. file .. "." ..
			    DEFENCODING .. ".src")
		end
	end
	end
	end
end

local function sort_files(kind, files)
	local function rank(x)
		if kind == "colldef" then
			if x == "en_x_US.UTF-8" or x == "ru_x_RU.UTF-8" or
			    x == "ca_x_AD.UTF-8" then
				return 1
			end
			return 2
		elseif kind == "ctypedef" then
			if x == "C_x_x.UTF-8" then
				return 1
			elseif x:find("^en_x_US") then
				return 2
			elseif x:find("^en_x_GB%.ISO8859%-15") or
			    x:find("^ru_x_RU") then
				return 3
			end
			return 4
		end
		if x == "en_x_US.UTF-8" then
			return 1
		elseif x:find("_Comm_", 1, true) then
			return 3
		end
		return 2
	end

	table.sort(files, function(a, b)
		local ra, rb = rank(a), rank(b)
		if ra ~= rb then
			return ra < rb
		end
		local ua, ub = a:upper(), b:upper()
		if ua == ub then
			return a < b
		end
		return ua > ub
	end)
end

local function make_makefile()
	io.write("Creating Makefile for " .. TYPE .. "\n")

	local SRCOUT, SRCOUT2, SRCOUT3, SRCOUT4, MAPLOC
	SRCOUT3, SRCOUT4 = "", ""
	if TYPE == "colldef" then
		SRCOUT = "localedef ${LOCALEDEF_ENDIAN} -D -U " ..
		    "-i ${.IMPSRC} \\\n" ..
		    "\t-V ${CLDR_VERSION} \\\n" ..
		    "\t-f ${MAPLOC}/map.${.TARGET:T:R:E:C/@.*//} " ..
		    "${.OBJDIR}/${.IMPSRC:T:R}"
		MAPLOC = "MAPLOC=\t\t${.CURDIR}/../../tools/tools/" ..
		    "locale/etc/final-maps\n"
		SRCOUT2 = "LC_COLLATE"
		SRCOUT3 = "" ..
		    ".for f t in ${LOCALES_MAPPED}\n" ..
		    "FILES+=\t$t.LC_COLLATE\n" ..
		    "FILESDIR_$t.LC_COLLATE=\t${LOCALEDIR}/$t\n" ..
		    "FILESDIR_$t.LC_COLLATEPACKAGE=\tlocales\n" ..
		    "$t.LC_COLLATE: ${.CURDIR}/$f.src\n" ..
		    "\tlocaledef ${LOCALEDEF_ENDIAN} -D -U " ..
		    "-i ${.ALLSRC} \\\n" ..
		    "\t-V ${CLDR_VERSION} \\\n" ..
		    "\t\t-f ${MAPLOC}/map.${.TARGET:T:R:E:C/@.*//} \\\n" ..
		    "\t\t${.OBJDIR}/${.TARGET:T:R}\n" ..
		    ".endfor\n\n"
		SRCOUT4 = "## LOCALES_MAPPED\n"
	elseif TYPE == "ctypedef" then
		SRCOUT = "localedef ${LOCALEDEF_ENDIAN} -D -U -c " ..
		    "-w ${MAPLOC}/widths.txt \\\n" ..
		    "\t-f ${MAPLOC}/map.${.IMPSRC:T:R:E} " ..
		    "\\\n\t-i ${.IMPSRC} ${.OBJDIR}/${.IMPSRC:T:R} " ..
		    " || true"
		SRCOUT2 = "LC_CTYPE"
		MAPLOC = "MAPLOC=\t\t${.CURDIR}/../../tools/tools/" ..
		    "locale/etc/final-maps\n"
		SRCOUT3 = "## SYMPAIRS\n\n" ..
		    ".for s t in ${SYMPAIRS}\n" ..
		    "${t:S/src$/LC_CTYPE/}: " ..
		    "$s\n" ..
		    "\tlocaledef ${LOCALEDEF_ENDIAN} -D -U -c " ..
		    "-w ${MAPLOC}/widths.txt \\\n" ..
		    "\t-f ${MAPLOC}/map.${.TARGET:T:R:C/^.*\\.//} " ..
		    "\\\n\t-i ${.ALLSRC} ${.OBJDIR}/${.TARGET:T:R} " ..
		    " || true\n" ..
		    ".endfor\n\n"
	else
		SRCOUT = "grep -v -E '^(#$$|#[ ])' < ${.IMPSRC} > ${.TARGET}"
		SRCOUT2 = "out"
		MAPLOC = ""
	end

	local out = assert(io.open(TYPE .. ".draft/Makefile", "w"))
	out:write("# Warning: Do not edit. This file is automatically generated from the\n",
	    "# tools in /usr/src/tools/tools/locale.\n",
	    "\n",
	    "PACKAGE=\tlocales\n",
	    "LOCALEDIR=\t${SHAREDIR}/locale\n",
	    "FILESNAME=\t", FILESNAMES[TYPE], "\n",
	    ".SUFFIXES:\t.src .", SRCOUT2, "\n",
	    MAPLOC, "\n")

	if TYPE == "colldef" then
		out:write("CLDR_VERSION=\t\"", CLDR_VERSION, "\"\n\n")
	end
	if TYPE == "colldef" or TYPE == "ctypedef" then
		out:write(".include <bsd.endian.mk>\n\n")
	end
	out:write(".src.", SRCOUT2, ":\n\t", SRCOUT, "\n\n## PLACEHOLDER\n\n",
	    SRCOUT4, "\n\n")

	for _, h in ipairs(HASHES) do
		local files = {}
		for file in pairs(HASHTABLE[h]) do
			files[#files + 1] = file
		end
		sort_files(TYPE, files)
		if #files > 1 then
			local link = table.remove(files, 1)
			link = link:gsub("_x_x", ""):gsub("_x_", "_")
			for _, file in ipairs(files) do
				local a = split(file, "_")
				local last = a[#a]
				local b = split(last, ".")
				file = file:gsub("_x_", "_")
				out:write("SAME+=\t\t", link, " ", file, "\n")
				LANGUAGES[a[1]][a[2]].data[b[1]][b[2]] = nil
			end
		end
	end

	for _, l in ipairs(sorted_keys(LANGUAGES)) do
	for _, f in ipairs(sorted_keys(LANGUAGES[l])) do
	for _, c in ipairs(sorted_keys(LANGUAGES[l][f].data)) do
		if LANGUAGES[l][f].data[c][DEFENCODING] == 0 then
			io.write("Skipping " .. l .. "_" ..
			    (f == "x" and "" or (f .. "_")) .. c ..
			    " - not read\n")
		elseif LANGUAGES[l][f].data[c][DEFENCODING] ~= nil then
			local file = basefile(l, f, c)
			out:write("LOCALES+=\t", file, ".", DEFENCODING, "\n")
		end
	end
	end
	end

	out:write("\n",
	    "FILES=\t\t${LOCALES:S/$/.", SRCOUT2, "/}\n",
	    "CLEANFILES=\t${FILES}\n",
	    "\n",
	    ".for f t in ${SAME}\n",
	    "DIRS+=\t\tLOCALEDIR_$t\n",
	    "LOCALEDIR_$t=\t${LOCALEDIR}/$t\n",
	    "LOCALEDIR_$tPACKAGE=\tlocales\n",
	    "SYMLINKS+=\t../$f/${FILESNAME} \\\n",
	    "    ${LOCALEDIR}/$t/${FILESNAME}\n",
	    ".endfor\n",
	    "\n",
	    ".for f in ${LOCALES}\n",
	    "FILESDIR_${f}.", SRCOUT2, "= ${LOCALEDIR}/${f}\n",
	    "FILESDIR_${f}.", SRCOUT2, "PACKAGE= locales\n",
	    ".endfor\n",
	    "\n",
	    SRCOUT3, ".include <bsd.prog.mk>\n")
	out:close()
end

local function parse_args(argv)
	local o = {}

	for _, a in ipairs(argv) do
		local k, v = a:match("^%-%-([%w]+)=(.*)$")
		if k ~= nil then
			o[k] = v
		end
	end
	return o
end

local function main()
	local o = parse_args(arg)

	UNIDIR = o.unidir
	ETCDIR = o.etc
	LOCALES = o.locales
	TYPE = o.type
	if UNIDIR == nil or ETCDIR == nil or LOCALES == nil or TYPE == nil then
		die("usage: flua cldr2def.lua --unidir=<unidir> --etc=<etcdir> " ..
		    "--locales=<locales> --type=<type>")
	end

	get_languages()

	UTF8MAP = get_utfmap(UNIDIR .. "/posix/" .. DEFENCODING .. ".cm")

	if TYPE == "colldef" then
		transform_collation()
		make_makefile()
	elseif TYPE == "ctypedef" then
		transform_ctypes()
		make_makefile()
	elseif TYPE == "numericdef" then
		set_keys({
			"decimal_point", "s",
			"thousands_sep", "s",
			"grouping", "ai",
		})
		get_fields()
		print_fields()
		make_makefile()
	elseif TYPE == "monetdef" then
		set_keys({
			"int_curr_symbol", "s",
			"currency_symbol", "s",
			"mon_decimal_point", "s",
			"mon_thousands_sep", "s",
			"mon_grouping", "ai",
			"positive_sign", "s",
			"negative_sign", "s",
			"int_frac_digits", "i",
			"frac_digits", "i",
			"p_cs_precedes", "i",
			"p_sep_by_space", "i",
			"n_cs_precedes", "i",
			"n_sep_by_space", "i",
			"p_sign_posn", "i",
			"n_sign_posn", "i",
			"int_p_cs_precedes", "i",
			"int_n_cs_precedes", "i",
			"int_p_sep_by_space", "i",
			"int_n_sep_by_space", "i",
			"int_p_sign_posn", "i",
			"int_n_sign_posn", "i",
		})
		get_fields()
		print_fields()
		make_makefile()
	elseif TYPE == "msgdef" then
		set_keys({
			"yesexpr", "s",
			"noexpr", "s",
			"yesstr", "s",
			"nostr", "s",
		})
		get_fields()
		print_fields()
		make_makefile()
	elseif TYPE == "timedef" then
		set_keys({
			"abmon", "<cbabmon<abmon<as",
			"mon", "as",
			"abday", "as",
			"day", "as",
			"t_fmt", "s",
			"d_fmt", "<dformat<d_fmt<s",
			"c_fmt", "<cformat<d_t_fmt<s",
			"am_pm", "<cbampm<am_pm<as",
			"d_t_fmt", "<dtformat<d_t_fmt<s",
			"altmon", "<altmon<mon<as",
			"md_order", "<mdorder<d_fmt<s",
			"t_fmt_ampm", "s",
		})
		get_fields()
		print_fields()
		make_makefile()
	else
		die("Unknown type %s", TYPE)
	end
end

main()
