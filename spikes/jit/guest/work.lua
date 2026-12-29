-- SPDX-License-Identifier: GPL-3.0-or-later

-- An interpreter's loop: indirect branches, tables, strings and a garbage collector.
local t0 = os.clock()
local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
local h = fib(30)
local words = {}
for i = 1, 200000 do
  local k = "k" .. (i * 7919 % 5003)
  words[k] = (words[k] or 0) + i
end
local keys = {}
for k in pairs(words) do keys[#keys + 1] = k end
table.sort(keys)
for i, k in ipairs(keys) do h = (h * 31 + words[k] + #k * i) % 1000000007 end
local s = 0.0
for i = 1, 3000000 do s = s + (i % 7) * 0.5 end
print(string.format("lua        %9.3f %d.%.0f", (os.clock() - t0) * 1000, h, s))
