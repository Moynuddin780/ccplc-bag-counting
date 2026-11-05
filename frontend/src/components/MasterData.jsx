import { useMemo, useState } from "react";
import { api } from "../api.js";
import { MONO } from "../theme.js";
import { Btn, Chip, Field, Ic, Modal } from "./kit.jsx";

/* ============================================================
   MASTER DATA — conveyor belts and saved vessels (dashboard).
   A conveyor belt is a camera slot on the backend: adding one reserves the next free slot (its
   camera is connected later on the Camera Configuration page); removing one frees the slot with its
   camera, counting geometry and shipment setup. Saved vessels fill the shipment setup in one pick.
   ============================================================ */

export function AddBeltModal({ nextSlot, onClose, onAdded, flash }) {
  const [name, setName] = useState("");
  const [location, setLocation] = useState("");
  const [busy, setBusy] = useState(false);

  const add = async () => {
    setBusy(true);
    try {
      const saved = await api.post("/api/belts", { name: name.trim(), location: location.trim() });
      onAdded(saved);
      flash(`Belt ${saved.belt} (${saved.name}) added — connect its camera in Camera Configuration`, "ok");
      onClose();
    } catch (e) {
      flash(`Could not add the belt: ${e.message}`, "error");
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal title="Add Conveyor Belt" sub={`Becomes belt ${nextSlot} · add as many belts as the plant has`} w={460} onClose={onClose}
      footer={<>
        <Btn kind="soft" onClick={onClose}>Cancel</Btn>
        <Btn kind="primary" icon="plus" onClick={add} disabled={busy}>{busy ? "Adding…" : `Add Belt ${nextSlot}`}</Btn>
      </>}>
      <div style={{ display: "grid", gap: 12 }}>
        <Field label="Belt name" value={name} onChange={setName} placeholder={`Loading Point ${nextSlot}`} />
        <Field label="Location" value={location} onChange={setLocation} placeholder="Jetty 2 · conveyor head" />
        <div style={{ fontSize: 11.5, color: "var(--mut)", lineHeight: 1.6 }}>
          The belt appears on the dashboard with its own shipment setup and session controls. Connect its IP camera
          (or a recorded video) and draw the counting zone on the <b>Camera Configuration</b> page — until then
          the belt counts nothing automatically (manual entries still work).
        </div>
      </div>
    </Modal>
  );
}

export function RemoveBeltModal({ belt, name, sessionState, onClose, onRemoved, flash }) {
  const [busy, setBusy] = useState(false);
  const blocked = sessionState && sessionState !== "stopped";

  const remove = async () => {
    setBusy(true);
    try {
      await api.del(`/api/belts/${belt}`);
      onRemoved(belt);
      flash(`Belt ${belt} removed`, "ok");
      onClose();
    } catch (e) {
      flash(`Could not remove belt ${belt}: ${e.message}`, "error");
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal title={`Remove Belt ${belt}?`} sub={name} w={460} onClose={onClose}
      footer={<>
        <Btn kind="soft" onClick={onClose}>Cancel</Btn>
        <Btn kind="danger" icon="trash" onClick={remove} disabled={busy || blocked}>{busy ? "Removing…" : "Remove belt"}</Btn>
      </>}>
      {blocked ? (
        <div style={{ fontSize: 12.5, color: "var(--red)", lineHeight: 1.6 }}>
          Belt {belt} has a <b>{sessionState}</b> loading session. Stop the session first — its report is saved when it stops.
        </div>
      ) : (
        <div style={{ fontSize: 12.5, color: "var(--mut)", lineHeight: 1.6 }}>
          The belt disappears from the dashboard. Its camera, stream URLs, counting zone and shipment setup are removed
          and the slot becomes free. Reports of finished sessions are kept.
        </div>
      )}
    </Modal>
  );
}

const EMPTY = { vessel: "", shipment: "", destination: "" };

export function VesselManager({ vessels, reload, current, activeBelt, canApply, onApply, onClose, flash }) {
  const [form, setForm] = useState(EMPTY);
  const [editId, setEditId] = useState(null);
  const [confirmId, setConfirmId] = useState(null);
  const [filter, setFilter] = useState("");
  const [busy, setBusy] = useState(false);
  const set = (k) => (v) => setForm((f) => ({ ...f, [k]: v }));

  const shown = useMemo(() => {
    const q = filter.trim().toLowerCase();
    return q ? vessels.filter((v) => `${v.vessel} ${v.shipment} ${v.destination}`.toLowerCase().includes(q)) : vessels;
  }, [vessels, filter]);
  const duplicate = form.vessel.trim() &&
    vessels.some((v) => v.id !== editId && v.vessel.toLowerCase() === form.vessel.trim().toLowerCase());

  const save = async () => {
    setBusy(true);
    try {
      const body = { vessel: form.vessel.trim(), shipment: form.shipment.trim(), destination: form.destination.trim() };
      if (editId) await api.put(`/api/vessels/${editId}`, body);
      else await api.post("/api/vessels", body);
      flash(editId ? `${body.vessel} updated` : `${body.vessel} added to the vessel list`, "ok");
      setForm(EMPTY);
      setEditId(null);
      await reload();
    } catch (e) {
      flash(`Could not save the vessel: ${e.message}`, "error");
    } finally {
      setBusy(false);
    }
  };

  const remove = async (v) => {
    setBusy(true);
    try {
      await api.del(`/api/vessels/${v.id}`);
      flash(`${v.vessel} removed from the vessel list`, "ok");
      if (editId === v.id) {
        setEditId(null);
        setForm(EMPTY);
      }
      setConfirmId(null);
      await reload();
    } catch (e) {
      flash(`Could not remove ${v.vessel}: ${e.message}`, "error");
    } finally {
      setBusy(false);
    }
  };

  const edit = (v) => {
    setEditId(v.id);
    setForm({ vessel: v.vessel, shipment: v.shipment || "", destination: v.destination || "" });
    setConfirmId(null);
  };

  return (
    <Modal title="Vessels" sub={`${vessels.length} saved · picking one fills the vessel, shipment no. and destination`} w={760} onClose={onClose}
      footer={<Btn kind="soft" onClick={onClose}>Close</Btn>}>
      <div style={{ display: "grid", gap: 16 }}>
        <div style={{ border: "1px solid var(--line)", borderRadius: 12, padding: 14, background: "var(--panel2)", display: "grid", gap: 12 }}>
          <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", gap: 8, flexWrap: "wrap" }}>
            <b style={{ fontSize: 13 }}>{editId ? "Edit vessel" : "Add vessel"}</b>
            {!editId && current?.vessel && (
              <Btn sm kind="ghost" icon="swap" onClick={() => setForm({ vessel: current.vessel, shipment: current.shipment || "", destination: current.destination || "" })}
                title="Copy the vessel, shipment no. and destination typed on the dashboard">
                Use Belt {activeBelt} setup
              </Btn>
            )}
          </div>
          <div style={{ display: "grid", gridTemplateColumns: "1.3fr 1fr 1.2fr", gap: 10 }}>
            <Field label="Vessel name" value={form.vessel} onChange={set("vessel")} placeholder="MV …"
              error={duplicate ? "Already in the list" : ""} />
            <Field label="Shipment no." value={form.shipment} onChange={set("shipment")} placeholder="SHP-XXXX-XXX" mono />
            <Field label="Destination" value={form.destination} onChange={set("destination")} placeholder="Port / anchorage" />
          </div>
          <div style={{ display: "flex", justifyContent: "flex-end", gap: 8 }}>
            {editId && <Btn sm kind="soft" onClick={() => { setEditId(null); setForm(EMPTY); }}>Cancel edit</Btn>}
            <Btn sm kind="primary" icon={editId ? "check" : "plus"} onClick={save} disabled={busy || !form.vessel.trim() || duplicate}>
              {editId ? "Save changes" : "Add vessel"}
            </Btn>
          </div>
        </div>

        <div style={{ display: "grid", gap: 8 }}>
          <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", gap: 10 }}>
            <b style={{ fontSize: 13 }}>Saved vessels</b>
            {vessels.length > 6 && (
              <input value={filter} onChange={(e) => setFilter(e.target.value)} placeholder="Search…" spellCheck={false}
                style={{ width: 200, padding: "6px 10px", borderRadius: 8, background: "var(--panel2)", border: "1px solid var(--line)", color: "var(--ink)", fontSize: 12, outline: "none" }} />
            )}
          </div>
          {shown.length === 0 ? (
            <div style={{ fontSize: 12, color: "var(--dim)", padding: "14px 0" }}>
              {vessels.length ? "No vessel matches the search." : "No saved vessels yet — add the first one above."}
            </div>
          ) : (
            <div style={{ border: "1px solid var(--line)", borderRadius: 12, overflow: "hidden" }}>
              {shown.map((v, i) => (
                <div key={v.id} style={{
                  display: "grid", gridTemplateColumns: "1.3fr 1fr 1.2fr auto", gap: 10, alignItems: "center", padding: "9px 12px",
                  borderTop: i ? "1px solid var(--line)" : "none", background: editId === v.id ? "rgba(63,193,232,.08)" : "transparent",
                }}>
                  <span style={{ fontWeight: 600, fontSize: 12.5, overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }} title={v.vessel}>
                    {v.vessel}{current?.vessel === v.vessel && <span style={{ marginLeft: 6 }}><Chip kind="info" sm>belt {activeBelt}</Chip></span>}
                  </span>
                  <span style={{ fontSize: 11.5, color: "var(--mut)", fontFamily: MONO }}>{v.shipment || "—"}</span>
                  <span style={{ fontSize: 11.5, color: "var(--mut)", overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }} title={v.destination}>{v.destination || "—"}</span>
                  <span style={{ display: "flex", gap: 4, alignItems: "center", justifyContent: "flex-end" }}>
                    {confirmId === v.id ? (
                      <>
                        <span style={{ fontSize: 11, color: "var(--red)", marginRight: 4 }}>Remove?</span>
                        <Btn sm kind="danger" onClick={() => remove(v)} disabled={busy}>Yes</Btn>
                        <Btn sm kind="soft" onClick={() => setConfirmId(null)}>No</Btn>
                      </>
                    ) : (
                      <>
                        <Btn sm kind="ghost" onClick={() => { onApply(v); onClose(); }} disabled={!canApply}
                          title={canApply ? `Fill Belt ${activeBelt}'s shipment setup with this vessel` : `Belt ${activeBelt}'s session is running — its setup is locked`}>
                          Use
                        </Btn>
                        <button className="kicon" onClick={() => edit(v)} title="Edit"><Ic k="settings" s={15} c="var(--mut)" /></button>
                        <button className="kicon" onClick={() => setConfirmId(v.id)} title="Remove from the list"><Ic k="trash" s={15} c="var(--red)" /></button>
                      </>
                    )}
                  </span>
                </div>
              ))}
            </div>
          )}
        </div>
      </div>
    </Modal>
  );
}
