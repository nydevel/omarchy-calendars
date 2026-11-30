// Translation catalogs:  node --test tests/
// Every catalog has every key, with the same %N placeholders, and plural
// entries carry the categories their language needs.
import { test } from "node:test"
import assert from "node:assert/strict"
import { readFileSync, readdirSync } from "node:fs"

const dir = new URL("../i18n/", import.meta.url)
const load = name => JSON.parse(readFileSync(new URL(name, dir), "utf8"))
const en = load("en.json")
const languages = readdirSync(dir).filter(f => f.endsWith(".json"))
const pluralNeeds = { en: ["one", "other"], es: ["one", "other"], ru: ["one", "few", "many", "other"], "zh-CN": ["other"], ko: ["other"], ja: ["other"] }

const placeholders = value => {
  const text = typeof value === "string" ? value : Object.values(value).join(" ")
  return [...new Set(text.match(/%\d/g) || [])].sort()
}

test("the expected languages ship", () => {
  assert.deepEqual(languages.sort(), ["en.json", "es.json", "ja.json", "ko.json", "ru.json", "zh-CN.json"])
})

for (const file of languages) {
  const lang = file.replace(/\.json$/, "")
  const catalog = load(file)

  test(`${lang}: same keys as English`, () => {
    assert.deepEqual(Object.keys(catalog).sort(), Object.keys(en).sort())
  })

  test(`${lang}: placeholders and plural forms`, () => {
    for (const [key, value] of Object.entries(catalog)) {
      assert.deepEqual(placeholders(value), placeholders(en[key]), `${lang} ${key}`)
      assert.equal(typeof value === "object", typeof en[key] === "object", `${lang} ${key} plural shape`)
      if (typeof value === "object")
        for (const category of pluralNeeds[lang]) assert.ok(value[category], `${lang} ${key} needs "${category}"`)
      const text = typeof value === "string" ? value : Object.values(value).join("")
      assert.ok(!/<[a-z]/i.test(text), `${lang} ${key} must not contain markup`)
    }
  })
}

test("every key the QML uses exists", () => {
  const sources = ["Panel.qml", "BarWidget.qml", "Model.js"].map(f => readFileSync(new URL(`../${f}`, import.meta.url), "utf8")).join("\n")
  const used = new Set([...sources.matchAll(/strings\.tn?\("([a-zA-Z.]+[a-zA-Z])"/g)].map(m => m[1]))
  for (const m of sources.matchAll(/"(editor\.[a-zA-Z]+)"/g)) used.add(m[1])
  for (const key of used) assert.ok(key in en, `missing ${key}`)
})
