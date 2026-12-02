-- Lua в BpOS (программа Linux, v3.9): lua /DOCS/FIB.LUA
local function fib(n)
  local a, b = 0, 1
  for _ = 1, n do a, b = b, a + b end
  return a
end

for i = 10, 50, 10 do
  print(string.format("fib(%d) = %d", i, fib(i)))
end

local words = {}
for w in io.lines("/DOCS/POEM.TXT") do
  for x in w:gmatch("%a+") do words[#words + 1] = x:lower() end
end
table.sort(words)
print(#words .. " words in POEM.TXT, first: " .. (words[1] or "-") .. ", last: " .. (words[#words] or "-"))
print(string.format("pi = %.10f, sqrt(2) = %.6f", math.pi, math.sqrt(2)))
print("time: " .. os.date("!%Y-%m-%d %H:%M:%S") .. " UTC")
