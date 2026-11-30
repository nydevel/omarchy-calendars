// Model.js under node:  node --test tests/
// Run with TZ set to check local-time handling, e.g. TZ=America/Santiago.
import { test } from "node:test"
import assert from "node:assert/strict"
import { createRequire } from "node:module"

const Model = createRequire(import.meta.url)("../Model.js")

test("month grid is always six full weeks", () => {
  const weeks = Model.monthGrid(2026, 1, 1, "2026-02-14")
  assert.equal(weeks.length, 6)
  assert.ok(weeks.every(w => w.days.length === 7))
  assert.deepEqual(Model.gridRange(weeks), { from: "2026-01-26", to: "2026-03-09" })
})

test("date keys are validated", () => {
  assert.deepEqual(Model.parseDateKey("2026-02-28"), { year: 2026, month: 1, day: 28 })
  assert.equal(Model.parseDateKey("2026-02-30"), null)
  assert.equal(Model.parseDateKey("1900-01-01"), null)
  assert.equal(Model.addDaysKey("2026-12-31", 1), "2027-01-01")
  assert.equal(Model.daysBetweenKeys("2026-03-01", "2026-03-08"), 7)
})

test("timed events land on their local days", () => {
  const start = new Date(2026, 10, 23, 23, 0)
  const end = new Date(2026, 10, 24, 1, 0)
  const ev = { start: start.toISOString(), end: end.toISOString() }
  assert.deepEqual(Model.eventDayKeys(ev), ["2026-11-23", "2026-11-24"])
  const midnight = { start: new Date(2026, 10, 23, 22).toISOString(), end: new Date(2026, 10, 24, 0).toISOString() }
  assert.deepEqual(Model.eventDayKeys(midnight), ["2026-11-23"])
})

test("all-day end dates are exclusive", () => {
  assert.deepEqual(Model.eventDayKeys({ allDay: true, startDate: "2026-11-23", endDate: "2026-11-25" }), ["2026-11-23", "2026-11-24"])
  assert.deepEqual(Model.eventDayKeys({ allDay: true, startDate: "2026-11-23", endDate: "2026-11-23" }), ["2026-11-23"])
})

test("long events are capped", () => {
  const ev = { allDay: true, startDate: "2026-01-01", endDate: "2027-01-01" }
  assert.equal(Model.eventDayKeys(ev).length, Model.MAX_DAYS_PER_EVENT ?? 62)
})

test("agenda order: all-day first, then by start", () => {
  const at = h => new Date(2026, 10, 23, h).toISOString()
  const days = Model.groupByDay([
    { title: "b", start: at(10), end: at(11) },
    { title: "a", start: at(9), end: at(10) },
    { title: "x", allDay: true, startDate: "2026-11-23", endDate: "2026-11-24" },
  ])
  assert.deepEqual(days["2026-11-23"].map(e => e.title), ["x", "a", "b"])
})

test("day dots are distinct valid colours", () => {
  const list = [{ color: "#ff0000" }, { color: "#ff0000" }, { color: "javascript:x" }, { color: "#00ff00" }, { color: "#0000ff" }]
  assert.deepEqual(Model.dayDots(list, 3), ["#ff0000", "#4285f4", "#00ff00"])
})

test("times parse leniently and reject nonsense", () => {
  assert.deepEqual(Model.parseTime("9"), { hour: 9, minute: 0 })
  assert.deepEqual(Model.parseTime("09.30"), { hour: 9, minute: 30 })
  assert.deepEqual(Model.parseTime("0930"), { hour: 9, minute: 30 })
  assert.equal(Model.parseTime("24:00"), null)
  assert.equal(Model.parseTime("9:7"), null)
  assert.equal(Model.parseTime("abc"), null)
})

test("isoLocal keeps the wall time and offset", () => {
  const d = new Date(2026, 5, 1, 8, 5)
  const iso = Model.isoLocal(d)
  assert.match(iso, /^2026-06-01T08:05:00[+-]\d{2}:\d{2}$/)
  assert.equal(new Date(iso).getTime(), d.getTime())
})

test("draft from a timed form", () => {
  const form = { ...Model.newForm("2026-11-23", new Date(2026, 0, 1), { account: "a", id: "c" }),
                 title: "  Lunch  ", startTime: "12:00", endTime: "13:30", reminder: "15" }
  const draft = Model.draftFromForm(form)
  assert.equal(draft.title, "Lunch")
  assert.equal(draft.account, "a")
  assert.deepEqual(draft.reminders, { useDefault: false, minutes: [15] })
  assert.equal(new Date(draft.end) - new Date(draft.start), 90 * 60000)
  assert.equal(draft.id, undefined)
})

test("an end before the start runs past midnight", () => {
  const draft = Model.draftFromForm({ date: "2026-11-23", startTime: "23:00", endTime: "01:00", reminder: "default" })
  assert.equal(new Date(draft.end) - new Date(draft.start), 2 * 3600000)
})

test("all-day drafts use an exclusive end", () => {
  const draft = Model.draftFromForm({ allDay: true, date: "2026-11-23", endDate: "2026-11-24", reminder: "none" })
  assert.equal(draft.start, "2026-11-23")
  assert.equal(draft.end, "2026-11-25")
  assert.deepEqual(draft.reminders, { useDefault: false, minutes: [] })
  assert.equal(Model.draftFromForm({ allDay: true, date: "2026-11-23", endDate: "2026-11-01" }).error, "editor.endBeforeStart")
  assert.equal(Model.draftFromForm({ date: "23.11.2026" }).error, "editor.invalidDate")
  assert.equal(Model.draftFromForm({ date: "2026-11-23", startTime: "x" }).error, "editor.invalidStartTime")
})

test("editing round-trips an event", () => {
  const ev = { id: "e1", account: "a", calendar: "c", title: "T", allDay: false, recurring: true, repeat: "none",
               start: new Date(2026, 10, 23, 9).toISOString(), end: new Date(2026, 10, 23, 10).toISOString(),
               reminders: { useDefault: false, minutes: [5, 30] } }
  const form = Model.formFromEvent(ev)
  assert.equal(form.startTime, "09:00")
  assert.equal(form.reminder, "custom")
  assert.equal(form.recurring, true)
  const draft = Model.draftFromForm(form)
  assert.equal(draft.id, "e1")
  assert.equal(draft.scope, "instance")
  assert.deepEqual(draft.reminders.minutes, [5, 30])
  assert.equal(draft.start, Model.isoLocal(new Date(2026, 10, 23, 9)))
})

test("reminder units", () => {
  assert.deepEqual(Model.reminderUnit(10080), { count: 1, unit: "weeks" })
  assert.deepEqual(Model.reminderUnit(2880), { count: 2, unit: "days" })
  assert.deepEqual(Model.reminderUnit(120), { count: 2, unit: "hours" })
  assert.deepEqual(Model.reminderUnit(90), { count: 90, unit: "minutes" })
})

test("only https links open", () => {
  assert.equal(Model.safeWebUrl("https://meet.google.com/x"), "https://meet.google.com/x")
  assert.equal(Model.safeWebUrl("javascript:alert(1)"), "")
  assert.equal(Model.safeWebUrl("http://example.com"), "")
  assert.equal(Model.safeWebUrl("https://a.b/\"onload"), "")
})

test("sync age", () => {
  const now = Date.parse("2026-11-23T12:00:00Z")
  assert.equal(Model.minutesSince("2026-11-23T11:50:00Z", now), 10)
  assert.equal(Model.needsSync("", now, 5), true)
  assert.equal(Model.needsSync("2026-11-23T11:58:00Z", now, 5), false)
})
