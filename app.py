"""WaterIA: API local para o protótipo de monitoramento de reservatório."""
from __future__ import annotations

import os
import sqlite3
from datetime import datetime, timezone, timedelta
from pathlib import Path
from typing import Any

from flask import Flask, jsonify, render_template, request

BASE_DIR = Path(__file__).resolve().parent
DB_PATH = Path(os.environ.get("WATERIA_DB", BASE_DIR / "data" / "wateria.db"))
app = Flask(__name__)

DEFAULTS = {
    "empty_distance_cm": 42.0,
    "full_distance_cm": 22.0,
    "tank_height_cm": 20.0,
    "capacity_liters": 10.0,
    "drop_threshold_pct": 12.0,
}


def connect() -> sqlite3.Connection:
    DB_PATH.parent.mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(DB_PATH)
    db.row_factory = sqlite3.Row
    return db


def initialize() -> None:
    with connect() as db:
        db.executescript("""
            CREATE TABLE IF NOT EXISTS readings (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                created_at TEXT NOT NULL,
                distance_cm REAL NOT NULL,
                level_pct REAL NOT NULL,
                level_cm REAL NOT NULL,
                liters REAL NOT NULL,
                device_id TEXT NOT NULL,
                source TEXT NOT NULL DEFAULT 'esp32'
            );
            CREATE TABLE IF NOT EXISTS settings (
                key TEXT PRIMARY KEY,
                value REAL NOT NULL
            );
            CREATE TABLE IF NOT EXISTS alerts (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                created_at TEXT NOT NULL,
                message TEXT NOT NULL,
                reason TEXT NOT NULL,
                method TEXT NOT NULL DEFAULT 'Regra de queda rápida',
                current_pct REAL NOT NULL,
                previous_pct REAL NOT NULL,
                acknowledged INTEGER NOT NULL DEFAULT 0
            );
        """)
        for key, value in DEFAULTS.items():
            db.execute("INSERT OR IGNORE INTO settings(key,value) VALUES(?,?)", (key, value))


def settings() -> dict[str, float]:
    with connect() as db:
        return {row["key"]: float(row["value"]) for row in db.execute("SELECT key,value FROM settings")}


def iso_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def calculate(distance: float, cfg: dict[str, float]) -> tuple[float, float, float]:
    span = cfg["empty_distance_cm"] - cfg["full_distance_cm"]
    if span <= 0:
        raise ValueError("A distância de vazio deve ser maior que a distância de cheio.")
    pct = max(0.0, min(100.0, (cfg["empty_distance_cm"] - distance) / span * 100))
    height = cfg["tank_height_cm"] * pct / 100
    liters = cfg["capacity_liters"] * pct / 100
    return round(pct, 1), round(height, 1), round(liters, 2)


def isolation_forest_result(history: list[sqlite3.Row], current_pct: float, previous_pct: float) -> tuple[bool, float | None]:
    """Treina com o histórico recente e pontua a leitura atual (sem rótulos)."""
    # O modelo precisa de histórico real para não fingir confiança com meia dúzia
    # de pontos. Durante o aquecimento, a regra física de queda rápida continua ativa.
    if len(history) < 20:
        return False, None
    try:
        from sklearn.ensemble import IsolationForest
        import numpy as np
    except ImportError:
        return False, None
    chronological = list(reversed(history))
    features: list[list[float]] = []
    prev = float(chronological[0]["level_pct"])
    for row in chronological[1:]:
        level = float(row["level_pct"])
        features.append([level, max(0.0, prev - level)])
        prev = level
    if len(features) < 19:
        return False, None
    model = IsolationForest(n_estimators=150, contamination=0.08, random_state=42)
    model.fit(np.asarray(features, dtype=float))
    sample = np.asarray([[current_pct, max(0.0, previous_pct - current_pct)]], dtype=float)
    prediction = int(model.predict(sample)[0])
    score = float(model.decision_function(sample)[0])
    return prediction == -1, round(score, 4)


def record(distance: float, device_id: str = "wateria-esp32", created_at: str | None = None) -> dict[str, Any]:
    cfg = settings()
    pct, height, liters = calculate(distance, cfg)
    timestamp = created_at or iso_now()
    if not isinstance(timestamp, str):
        raise ValueError("timestamp deve ser texto ISO 8601")
    try:
        parsed_timestamp = datetime.fromisoformat(timestamp.replace("Z", "+00:00"))
        if parsed_timestamp.tzinfo is None:
            parsed_timestamp = parsed_timestamp.replace(tzinfo=timezone.utc)
        timestamp = parsed_timestamp.isoformat(timespec="seconds")
    except ValueError as exc:
        raise ValueError("timestamp deve usar o formato ISO 8601") from exc
    with connect() as db:
        previous = db.execute("SELECT * FROM readings WHERE source='esp32' ORDER BY id DESC LIMIT 1").fetchone()
        history = db.execute("SELECT * FROM readings WHERE source='esp32' ORDER BY id DESC LIMIT 81").fetchall()
        ai_anomaly, ai_score = isolation_forest_result(history, pct, float(previous["level_pct"]) if previous else pct)
        db.execute(
            "INSERT INTO readings(created_at,distance_cm,level_pct,level_cm,liters,device_id,source) VALUES(?,?,?,?,?,?,?)",
            (timestamp, distance, pct, height, liters, device_id, "esp32"),
        )
        if previous:
            try:
                age = (datetime.fromisoformat(timestamp.replace("Z", "+00:00")) - datetime.fromisoformat(previous["created_at"].replace("Z", "+00:00"))).total_seconds()
            except (ValueError, TypeError, AttributeError):
                age = 0
            drop = float(previous["level_pct"]) - pct
            abrupt_drop = 0 <= age <= 30 and drop >= cfg["drop_threshold_pct"]
            if 0 <= age <= 30 and (ai_anomaly or abrupt_drop):
                method = "Isolation Forest" if ai_anomaly else "Regra de queda rápida"
                if ai_anomaly:
                    reason = f"O Isolation Forest isolou esta leitura frente às últimas {len(history)} medições (pontuação de decisão: {ai_score:.4f}; valores menores são mais atípicos)."
                    if abrupt_drop:
                        reason += f" Também houve queda de {drop:.1f} p.p. em {max(1, int(age))} s."
                else:
                    reason = f"O nível caiu {drop:.1f} pontos percentuais em {max(1, int(age))} s; limite configurado: {cfg['drop_threshold_pct']:.1f} p.p. em até 30 s. O modelo ainda está acumulando histórico (mínimo: 20 leituras)."
                db.execute(
                    "INSERT INTO alerts(created_at,message,reason,method,current_pct,previous_pct) VALUES(?,?,?,?,?,?)",
                    (timestamp, "Anomalia de nível detectada", reason, method, pct, float(previous["level_pct"])),
                )
        row = db.execute("SELECT * FROM readings WHERE source='esp32' ORDER BY id DESC LIMIT 1").fetchone()
    return dict(row)


@app.get("/")
def home():
    return render_template("index.html")


@app.get("/api/status")
def status():
    with connect() as db:
        latest = db.execute("SELECT * FROM readings WHERE source='esp32' ORDER BY id DESC LIMIT 1").fetchone()
        alert = db.execute("SELECT * FROM alerts WHERE acknowledged=0 ORDER BY id DESC LIMIT 1").fetchone()
        reading_count = db.execute("SELECT COUNT(*) FROM readings WHERE source='esp32'").fetchone()[0]
    online = False
    if latest:
        try:
            last_seen = datetime.fromisoformat(latest["created_at"].replace("Z", "+00:00"))
            online = timedelta(0) <= datetime.now(timezone.utc) - last_seen <= timedelta(seconds=12)
        except (ValueError, TypeError):
            pass
    return jsonify({"online": online, "latest": dict(latest) if latest else None, "alert": dict(alert) if alert else None, "settings": settings(), "reading_count": reading_count})


@app.get("/api/readings")
def get_readings():
    try:
        limit = max(1, min(500, int(request.args.get("limit", "120"))))
    except ValueError:
        return jsonify(error="limit deve ser um número inteiro"), 400
    with connect() as db:
        rows = db.execute("SELECT * FROM readings WHERE source='esp32' ORDER BY id DESC LIMIT ?", (limit,)).fetchall()
    return jsonify(list(reversed([dict(row) for row in rows])))


@app.post("/api/readings")
def post_reading():
    body = request.get_json(silent=True) or {}
    try:
        distance = float(body["distance_cm"])
        if not 2 <= distance <= 450:
            raise ValueError
        if body.get("source") != "esp32":
            return jsonify(error="Apenas leituras com source='esp32' são aceitas."), 400
        reading = record(distance, str(body.get("device_id", "wateria-esp32"))[:60], body.get("timestamp"))
    except (KeyError, TypeError, ValueError) as exc:
        return jsonify(error="Envie distance_cm numérica entre 2 e 450."), 400
    return jsonify(reading), 201


@app.get("/api/settings")
def get_settings():
    return jsonify(settings())


@app.put("/api/settings")
def put_settings():
    body = request.get_json(silent=True) or {}
    cfg = settings()
    try:
        for key in DEFAULTS:
            if key in body:
                value = float(body[key])
                if not 0 < value <= 500:
                    raise ValueError(f"{key} deve estar entre 0 e 500")
                cfg[key] = value
        if cfg["empty_distance_cm"] <= cfg["full_distance_cm"]:
            raise ValueError("A distância de vazio deve ser maior que a distância de cheio.")
    except (TypeError, ValueError) as exc:
        return jsonify(error=str(exc)), 400
    with connect() as db:
        db.executemany("INSERT INTO settings(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value", cfg.items())
    return jsonify(cfg)


@app.get("/api/alerts")
def get_alerts():
    with connect() as db:
        rows = db.execute("SELECT * FROM alerts ORDER BY id DESC LIMIT 30").fetchall()
    return jsonify([dict(row) for row in rows])


@app.post("/api/alerts/<int:alert_id>/ack")
def acknowledge(alert_id: int):
    with connect() as db:
        result = db.execute("UPDATE alerts SET acknowledged=1 WHERE id=?", (alert_id,))
    if result.rowcount == 0:
        return jsonify(error="Alerta não encontrado"), 404
    return jsonify(ok=True)


initialize()

if __name__ == "__main__":
    app.run(host="0.0.0.0", port=int(os.environ.get("PORT", "5000")), debug=False)
