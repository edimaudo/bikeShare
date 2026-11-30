(() => {
  'use strict';

  const state = {
    network: null,
    analytics: null,
    simulator: null,
    operatorDecisions: [],
    savedScenarios: [],
    activeView: 'overview',
    selectedStationId: null,
    selectedPortId: null,
    search: '',
    stationFilter: 'all',
    riskTypeFilter: 'all',
    trendRange: '15m',
    map: null,
    mapLayer: null,
    lastToast: 0
  };

  const $ = (id) => document.getElementById(id);
  const fmt = (value, digits = 0) => value === null || value === undefined || !Number.isFinite(Number(value)) ? '—' : Number(value).toFixed(digits);
  const escapeHtml = (value) => String(value ?? '').replace(/[&<>"']/g, ch => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[ch]));
  const stations = () => Array.isArray(state.network?.stations) ? state.network.stations : [];
  const analyticsStations = () => Array.isArray(state.analytics?.stations) ? state.analytics.stations : [];
  const stationById = (id) => stations().find(s => s.station_id === id);
  const riskById = (id) => analyticsStations().find(s => s.station_id === id);

  async function api(path, options = {}) {
    const response = await fetch(path, { headers: { 'Content-Type': 'application/json' }, ...options });
    if (!response.ok) throw new Error(`Request failed (${response.status})`);
    return response.json();
  }

  function toast(message, type = 'success') {
    const region = $('toast-region');
    const item = document.createElement('div');
    item.className = `toast ${type === 'error' ? 'error' : ''}`;
    item.textContent = message;
    region.appendChild(item);
    setTimeout(() => item.remove(), 3200);
  }

  function setView(view) {
    state.activeView = view;
    document.querySelectorAll('.nav-tab').forEach(tab => tab.classList.toggle('active', tab.dataset.view === view));
    document.querySelectorAll('.workspace-view').forEach(section => section.classList.toggle('active', section.id === `view-${view}`));
    if (view === 'overview') setTimeout(renderMap, 30);
  }

  async function postCommand(command) {
    const result = await api('/api/v1/simulator/commands', { method: 'POST', body: JSON.stringify(command) });
    if (!result.ok) throw new Error(result.message || result.error || 'Command failed');
    const commandId = Number(result.command_id || 0);
    if (commandId) {
      let acknowledged = false;
      for (let attempt = 0; attempt < 20; attempt += 1) {
        await new Promise(resolve => setTimeout(resolve, 50));
        state.simulator = await api('/api/v1/simulator');
        if (Number(state.simulator.last_command_id || 0) >= commandId) {
          acknowledged = true;
          if (Number(state.simulator.last_command_id) === commandId && state.simulator.last_command_status === 'rejected') {
            throw new Error(state.simulator.last_command_message || 'The controller rejected the command.');
          }
          break;
        }
      }
      if (!acknowledged) throw new Error('The controller did not acknowledge the command in time.');
    }
    state.analytics = await api('/api/v1/analytics');
    renderKpis();
    renderOperations();
    renderSimulator();
    renderIntegratedScenario();
    renderScenarioLibrary();
    return result;
  }

  async function refresh() {
    try {
      const [network, analytics, simulator, operatorDecisions, savedScenarios] = await Promise.all([
        api('/api/v1/network'), api('/api/v1/analytics'), api('/api/v1/simulator'),
        api('/api/v1/recommendation-decisions'), api('/api/v1/scenarios')
      ]);
      state.network = network;
      state.analytics = analytics;
      state.simulator = simulator;
      state.operatorDecisions = Array.isArray(operatorDecisions) ? operatorDecisions : [];
      state.savedScenarios = Array.isArray(savedScenarios) ? savedScenarios : [];
      if (!state.selectedStationId && stations().length) state.selectedStationId = stations()[0].station_id;
      if (!state.selectedPortId && Array.isArray(simulator.ports) && simulator.ports.length) state.selectedPortId = simulator.ports[0].port_id;
      renderAll();
    } catch (error) {
      if (Date.now() - state.lastToast > 10000) {
        toast(`Unable to reach Bike Station services: ${error.message}`, 'error');
        state.lastToast = Date.now();
      }
    }
  }

  function renderAll() {
    renderStatus();
    renderKpis();
    renderMap();
    renderAttention();
    renderTrend();
    renderStationTable();
    renderOperations();
    renderSimulator();
    renderIntegratedScenario();
    renderScenarioLibrary();
  }

  function renderStatus() {
    const source = state.network?.source || 'waiting';
    const live = source === 'gbfs_live';
    const status = $('data-status');
    status.classList.toggle('live', live);
    $('source-label').textContent = live ? 'LIVE GBFS' : source === 'demo_synthetic' ? 'DEMO DATA' : 'WAITING';
    $('mode-chip').textContent = live ? 'LIVE TORONTO FEED' : 'SYNTHETIC DEMO';
    $('updated-at').textContent = state.network?.updated_at ? new Date(state.network.updated_at).toLocaleTimeString([], {hour:'2-digit',minute:'2-digit',second:'2-digit'}) : '—';
    $('footer-source').textContent = live ? 'Source: Bike Share Toronto GBFS 3.0' : 'Synthetic demo records · Not current BIXI observations';
    $('trend-data-note').textContent = live ? 'Trend history accumulates from received snapshots' : 'Synthetic demonstration profile';
  }

  function renderKpis() {
    const a = state.analytics || {};
    const networkStations = stations();
    const operational = networkStations.filter(s => s.is_installed !== false && (s.is_renting !== false || s.is_returning !== false)).length;
    const bikes = networkStations.reduce((sum, s) => sum + Number(s.available_bikes || 0), 0);
    const docks = networkStations.reduce((sum, s) => sum + Number(s.available_docks || 0), 0);
    const capacity = networkStations.reduce((sum, s) => sum + Number(s.capacity || 0), 0);
    $('kpi-stations').textContent = operational.toLocaleString();
    $('kpi-bikes').textContent = bikes.toLocaleString();
    $('kpi-docks').textContent = docks.toLocaleString();
    $('kpi-risk').textContent = (Number(a.critical_count || 0) + Number(a.watch_count || 0)).toLocaleString();
    $('kpi-utilization').textContent = Number.isFinite(Number(a.utilization_percent)) ? `${fmt(a.utilization_percent, 1)}%` : capacity > 0 ? `${fmt(100 * bikes / capacity, 1)}%` : '—';
    const staleCount = Number(a.stale_count || 0);
    $('kpi-stale').textContent = staleCount.toLocaleString();
    $('kpi-stale-foot').textContent = `${Number(a.incomplete_count || 0)} incomplete · ${Number(a.availability_coverage_percent ?? 0).toFixed(1)}% coverage`; 
    $('kpi-stations-foot').textContent = `${networkStations.length} stations in current snapshot`;
    $('kpi-bikes-foot').textContent = state.network?.source === 'demo_synthetic' ? 'Synthetic demonstration inventory' : 'GBFS rentable inventory';
    $('kpi-risk-foot').textContent = `${a.critical_count || 0} critical · ${a.watch_count || 0} watch`;
    $('nav-risk-count').textContent = Number(a.critical_count || 0) + Number(a.watch_count || 0);
    $('ops-critical').textContent = Number(a.critical_count || 0);
    $('ops-watch').textContent = Number(a.watch_count || 0);
    $('ops-recommendations').textContent = Array.isArray(a.recommendations) ? a.recommendations.length : 0;
    $('ops-stale').textContent = staleCount.toLocaleString();
    const forecastModel = a.forecast_model || {};
    const modelLoaded = Boolean(forecastModel.loaded);
    $('model-label').textContent = modelLoaded ? 'Gradient-boosted demand model' : (a.synthetic ? 'Synthetic demo baseline' : 'Observed rate baseline');
    const modelBeatsBothBaselines = forecastModel.beats_baseline_departures === true && forecastModel.beats_baseline_arrivals === true;
    $('ops-model-note').textContent = a.synthetic
      ? 'Synthetic demonstration profiles are being used. They are not trained predictions from observed Toronto trip history.'
      : modelLoaded
        ? (modelBeatsBothBaselines
            ? `Historical model loaded and better than the weekday-hour baseline on both chronological holdout targets · ${Number(forecastModel.train_rows||0).toLocaleString()} training rows · ${Number(forecastModel.test_rows||0).toLocaleString()} holdout rows.`
            : 'Historical model loaded for inspection, but it did not outperform the weekday-hour baseline for both targets. Forecasts remain exploratory and do not escalate station risk or drive transfers.')
        : 'Observed 15-minute and 30-minute inventory-rate estimates are active. A trained 60-minute demand model is not currently loaded.';
    $('forecast-model-title').textContent = modelLoaded ? forecastModel.model_name : 'Historical demand model not trained';
    $('forecast-model-description').textContent = modelLoaded
      ? (a.synthetic
          ? 'A trained-model integration check is running against synthetic demonstration stations. These estimates are not Toronto observations or validated operational forecasts.'
          : `Trained on historical trip records in ${forecastModel.timezone || 'America/Toronto'}. Station shares use training-period records only. Forecasts are available where a matching station-hour profile and fresh live station status exist.`)
      : 'Bike Station is using observed 15-minute and 30-minute inventory rates. Import Toronto ridership CSV/ZIP files and train the optional model to enable 60-minute station forecasts.';
    if (modelLoaded) {
      const baselineAvailable = Number.isFinite(Number(forecastModel.baseline_mae_departures)) && Number.isFinite(Number(forecastModel.baseline_mae_arrivals));
      const departuresBeat = forecastModel.beats_baseline_departures === true;
      const arrivalsBeat = forecastModel.beats_baseline_arrivals === true;
      const baselineSummary = baselineAvailable
        ? `Model vs weekday-hour baseline: departures ${departuresBeat ? 'better' : 'not better'} · arrivals ${arrivalsBeat ? 'better' : 'not better'}.`
        : 'Baseline comparison unavailable for this model artifact.';
      $('forecast-model-meta').textContent = `${a.synthetic?'Synthetic integration test':'Training'} ${Number(forecastModel.train_rows||0).toLocaleString()} · Holdout ${Number(forecastModel.test_rows||0).toLocaleString()} · Departure MAE ${fmt(forecastModel.mae_departures,2)} (baseline ${fmt(forecastModel.baseline_mae_departures,2)}) · Arrival MAE ${fmt(forecastModel.mae_arrivals,2)} (baseline ${fmt(forecastModel.baseline_mae_arrivals,2)}) · ${baselineSummary} Station shares use training data through ${forecastModel.station_profile_training_end_local || forecastModel.training_end_local || 'the training cutoff'}.`;
    } else {
      $('forecast-model-meta').textContent = forecastModel.status === 'invalid_model'
        ? `Model file rejected: ${forecastModel.error || 'schema validation failed'}`
        : 'No trained model loaded · observed-rate baseline remains active';
    }
    $('forecast-model-status').classList.toggle('trained', modelLoaded && modelBeatsBothBaselines);
    $('forecast-model-status').classList.toggle('caution', modelLoaded && !modelBeatsBothBaselines);
  }

  function riskClass(risk) {
    if (risk === 'critical' || String(risk).startsWith('critical')) return 'critical';
    if (risk === 'watch' || String(risk).startsWith('watch')) return 'watch';
    if (risk === 'unavailable') return 'unavailable';
    if (risk === 'unknown' || risk === 'insufficient_data' || risk === 'stale') return 'unknown';
    return 'normal';
  }

  function riskText(risk) {
    if (risk === 'unknown' || risk === 'insufficient_data' || risk === 'stale') return 'Insufficient data';
    if (String(risk).includes('depletion')) return 'Depletion';
    if (String(risk).includes('saturation')) return 'Saturation';
    if (risk === 'critical') return 'Critical';
    if (risk === 'watch') return 'Watch';
    if (risk === 'unavailable') return 'Unavailable';
    return 'Normal';
  }

  function riskPill(risk) {
    const cls = riskClass(risk);
    return `<span class="risk-pill ${cls}">${escapeHtml(riskText(risk))}</span>`;
  }

  function etaText(s) {
    const eta = String(s.risk_type || '').includes('saturation') ? s.minutes_to_full : s.minutes_to_empty;
    if (eta === null || eta === undefined || !Number.isFinite(Number(eta))) return '—';
    if (Number(eta) <= 0) return 'Now';
    return `${Math.max(1, Math.round(Number(eta)))}m`;
  }

  function renderMap() {
    const container = $('station-map');
    if (!container || !stations().length) return;
    const enriched = stations().map(s => ({...s, ...(riskById(s.station_id) || {})}));
    if (window.L) {
      if (!state.map) {
        state.map = L.map(container, { zoomControl: true, scrollWheelZoom: false }).setView([43.653, -79.383], 13);
        L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', { maxZoom: 19, attribution: '&copy; OpenStreetMap contributors' }).addTo(state.map);
        state.mapLayer = L.layerGroup().addTo(state.map);
      }
      state.mapLayer.clearLayers();
      const bounds = [];
      enriched.forEach(s => {
        const lat = Number(s.latitude), lon = Number(s.longitude);
        if (!Number.isFinite(lat) || !Number.isFinite(lon)) return;
        bounds.push([lat, lon]);
        const cls = riskClass(s.risk);
        const color = cls === 'critical' ? '#c44444' : cls === 'watch' ? '#c58b2d' : cls === 'unknown' || cls === 'unavailable' ? '#8b979f' : '#268567';
        const marker = L.circleMarker([lat, lon], {radius: cls === 'critical' ? 9 : 7, color, weight: 2, fillColor: color, fillOpacity: .82});
        marker.bindTooltip(`<strong>${escapeHtml(s.name)}</strong><br>${Number(s.available_bikes||0)} bikes · ${Number(s.available_docks||0)} docks`, {direction:'top'});
        marker.on('click', () => { state.selectedStationId = s.station_id; setView('operations'); renderOperations(); });
        marker.addTo(state.mapLayer);
      });
      if (bounds.length > 1) state.map.fitBounds(bounds, {padding:[18,18], maxZoom:14});
      setTimeout(() => state.map.invalidateSize(), 50);
    } else {
      const lats = enriched.map(s => Number(s.latitude)).filter(Number.isFinite);
      const lons = enriched.map(s => Number(s.longitude)).filter(Number.isFinite);
      if (!lats.length || !lons.length) { container.innerHTML = '<div class="empty-state">Station coordinates are not available.</div>'; return; }
      const minLat = Math.min(...lats), maxLat = Math.max(...lats), minLon = Math.min(...lons), maxLon = Math.max(...lons);
      const w = 650, h = 300, pad = 36;
      const x = lon => pad + ((lon-minLon)/(maxLon-minLon || 1))*(w-pad*2);
      const y = lat => h-pad-((lat-minLat)/(maxLat-minLat || 1))*(h-pad*2);
      const markers = enriched.map((s, index) => {
        const cls = riskClass(s.risk); const color = cls==='critical'?'#c44444':cls==='watch'?'#c58b2d':cls==='unknown'||cls==='unavailable'?'#8b979f':'#268567';
        const markerX = x(Number(s.longitude)), markerY = y(Number(s.latitude));
        const label = `${index + 1}. ${s.name} · ${riskText(s.risk)}`;
        return `<g class="fallback-marker" data-station="${escapeHtml(s.station_id)}" tabindex="0" role="button" aria-label="Inspect station ${escapeHtml(label)}"><circle cx="${markerX}" cy="${markerY}" r="10" fill="${color}" stroke="#fff" stroke-width="3"/><text x="${markerX}" y="${markerY+3}" text-anchor="middle" fill="#fff" font-size="9" font-weight="700">${index+1}</text><title>${escapeHtml(label)}</title></g>`;
      }).join('');
      container.innerHTML = `<svg viewBox="0 0 ${w} ${h}" role="img" aria-label="Schematic station coordinate plot"><rect width="${w}" height="${h}" fill="#edf2f3"/><g stroke="#dbe4e6" stroke-width="14" fill="none" opacity=".8"><path d="M-10 65 L660 225 M-10 230 L650 70 M120 -20 L270 330 M450 -20 L530 330"/></g><g stroke="#fff" stroke-width="3" fill="none"><path d="M-10 65 L660 225 M-10 230 L650 70 M120 -20 L270 330 M450 -20 L530 330"/></g><g fill="#90a3a8" font-size="10" font-family="DM Sans, sans-serif"><text x="25" y="24">NORTH</text><text x="25" y="285">WATERFRONT</text><text x="535" y="24">EAST</text></g>${markers}</svg>`;
      container.querySelectorAll('.fallback-marker').forEach(m => {
        const openStation = () => { state.selectedStationId = m.dataset.station; setView('operations'); renderOperations(); };
        m.addEventListener('click', openStation);
        m.addEventListener('keydown', event => { if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); openStation(); } });
      });
    }
    $('map-station-count').textContent = `${enriched.length} stations plotted`;
  }

  function renderAttention() {
    const list = [...analyticsStations()].filter(s => s.risk === 'critical' || s.risk === 'watch').sort((a,b) => (b.risk_score||0)-(a.risk_score||0)).slice(0,5);
    $('attention-list').innerHTML = list.length ? list.map(s => {
      const isSat = String(s.risk_type).includes('saturation');
      return `<div class="attention-item" data-station="${escapeHtml(s.station_id)}"><span class="attention-strip ${riskClass(s.risk)}"></span><div><div class="attention-name">${escapeHtml(s.name)}</div><div class="attention-meta">${isSat ? `${s.available_docks} return docks` : `${s.available_bikes} available bikes`} · ${escapeHtml(riskText(s.risk_type))}</div></div><div class="attention-eta ${riskClass(s.risk)}">${etaText(s)}<small>${isSat?'to full':'to empty'}</small></div></div>`;
    }).join('') : '<div class="empty-state">No stations are currently classified as Watch or Critical.</div>';
    $('attention-list').querySelectorAll('[data-station]').forEach(el => el.addEventListener('click', () => { state.selectedStationId = el.dataset.station; setView('operations'); renderOperations(); }));
  }

  function drawLineChart(svg, bikes, docks, timestamps, range) {
    if (!svg) return;
    if (!bikes.length || !docks.length) {
      svg.innerHTML = '<text x="450" y="105" text-anchor="middle" fill="#87949c" font-size="13">History is accumulating. Trend points appear as snapshots are recorded.</text>';
      svg.dataset.points = '0';
      return;
    }
    const width = 900, height = 210, left = 48, right = 15, top = 13, bottom = 25;
    const maxVal = Math.max(10, ...bikes, ...docks) * 1.15;
    const x = i => left + (i / Math.max(1, bikes.length - 1)) * (width-left-right);
    const y = v => top + (1 - v / maxVal) * (height-top-bottom);
    const path = arr => arr.map((v,i) => `${i===0?'M':'L'}${x(i).toFixed(1)},${y(v).toFixed(1)}`).join(' ');
    const grid = [0,.25,.5,.75,1].map(p => `<line x1="${left}" y1="${top+p*(height-top-bottom)}" x2="${width-right}" y2="${top+p*(height-top-bottom)}" stroke="#e9eef0" stroke-dasharray="3 5"/><text x="${left-9}" y="${top+p*(height-top-bottom)+3}" text-anchor="end" fill="#9aa6ad" font-size="9">${Math.round(maxVal*(1-p))}</text>`).join('');
    const labelAt = i => {
      const ts = Number(timestamps[i] || 0);
      if (!ts) return i === 0 ? 'Start' : i === timestamps.length - 1 ? 'Now' : '';
      return new Date(ts * 1000).toLocaleTimeString([], {hour:'2-digit',minute:'2-digit'});
    };
    const indices = [...new Set([0, Math.floor((bikes.length-1)*.25), Math.floor((bikes.length-1)*.5), Math.floor((bikes.length-1)*.75), bikes.length-1])];
    const ticks = indices.map(i => `<text x="${x(i)}" y="${height-5}" fill="#9aa6ad" font-size="9" text-anchor="middle">${escapeHtml(labelAt(i))}</text>`).join('');
    const points = arr => arr.map((v,i) => `<circle cx="${x(i)}" cy="${y(v)}" r="${bikes.length < 12 ? 3 : 1.7}" fill="currentColor"/>`).join('');
    svg.innerHTML = `${grid}<path d="${path(bikes)}" fill="none" stroke="#3184ad" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/><path d="${path(docks)}" fill="none" stroke="#50a58b" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/><g fill="#3184ad">${points(bikes)}</g><g fill="#50a58b">${points(docks)}</g>${ticks}`;
    svg.dataset.points = String(bikes.length);
    svg.dataset.range = range;
  }

  function renderTrend() {
    const range = state.trendRange;
    const series = state.analytics?.trends?.[range] || [];
    if (!series.length) {
      drawLineChart($('availability-chart'), [], [], [], range);
      $('trend-data-note').textContent = 'No retained snapshots for this range yet';
      return;
    }
    const trendBikes = series.map(point => Number(point.available_bikes || 0));
    const trendDocks = series.map(point => Number(point.available_docks || 0));
    const timestamps = series.map(point => Number(point.timestamp || 0));
    drawLineChart($('availability-chart'), trendBikes, trendDocks, timestamps, range);
    const synthetic = series.some(point => Boolean(point.synthetic));
    const rangeCoverage = timestamps.length > 1 ? Math.max(0, (timestamps[timestamps.length - 1] - timestamps[0]) / 60) : 0;
    const coverageLabel = rangeCoverage >= 60 ? `${(rangeCoverage / 60).toFixed(1)}h span` : `${Math.round(rangeCoverage)}m span`;
    $('trend-data-note').textContent = `${synthetic ? 'Synthetic snapshots' : 'Observed snapshots'} · ${series.length} points · ${coverageLabel}`;
  }

  function renderStationTable() {
    const query = state.search.toLowerCase();
    const rows = stations().map(s => ({...s, ...(riskById(s.station_id)||{})})).filter(s => {
      const matchesSearch = !query || `${s.name} ${s.station_id} ${s.region||''}`.toLowerCase().includes(query);
      const matchesRisk = state.stationFilter === 'all' || s.risk === state.stationFilter;
      return matchesSearch && matchesRisk;
    });
    $('station-table-body').innerHTML = rows.length ? rows.map(s => `<tr><td class="station-cell">${escapeHtml(s.name)}<span class="station-id">${escapeHtml(s.station_id)}</span></td><td>${escapeHtml(s.region||'—')}</td><td class="table-number">${Number(s.available_bikes||0)}</td><td class="table-number">${Number(s.available_docks||0)}</td><td>${s.capacity||'—'}</td><td>${riskPill(s.risk||'normal')}</td><td><button class="row-action" data-open-station="${escapeHtml(s.station_id)}">Inspect →</button></td></tr>`).join('') : '<tr><td colspan="7" class="empty-cell">No stations match the selected filter.</td></tr>';
    $('station-table-body').querySelectorAll('[data-open-station]').forEach(b => b.addEventListener('click', () => { state.selectedStationId = b.dataset.openStation; setView('operations'); renderOperations(); }));
  }

  function renderOperations() {
    const riskRows = [...analyticsStations()].filter(s => {
      if (state.riskTypeFilter === 'all') return true;
      return String(s.risk_type||'').includes(state.riskTypeFilter);
    }).sort((a,b) => {
      const rank = r => r === 'critical' ? 4 : r === 'watch' ? 3 : r === 'normal' ? 2 : r === 'unavailable' ? 1 : 0;
      return rank(b.risk)-rank(a.risk) || (b.risk_score||0)-(a.risk_score||0);
    });
    $('risk-list').innerHTML = riskRows.length ? riskRows.map(s => `<div class="risk-row ${s.station_id===state.selectedStationId?'selected':''}" data-risk-station="${escapeHtml(s.station_id)}"><div><div class="risk-station">${escapeHtml(s.name)}</div><div class="risk-sub">${escapeHtml(s.station_id)} · ${escapeHtml(riskText(s.risk_type))}</div></div><div class="risk-metric">${s.effective_bikes ?? s.available_bikes}<small>${s.effective_bikes !== s.available_bikes ? 'Scenario bikes' : 'Bikes'}</small></div><div class="risk-metric">${s.available_docks}<small>Docks</small></div><div class="risk-metric risk-cell-eta">${etaText(s)}<small>${String(s.risk_type).includes('saturation')?'To full':'To empty'}</small></div></div>`).join('') : '<div class="empty-state">No station analytics are available.</div>';
    $('risk-list').querySelectorAll('[data-risk-station]').forEach(el => el.addEventListener('click', () => { state.selectedStationId = el.dataset.riskStation; renderOperations(); }));
    renderStationInsight();
    renderRecommendations();
  }

  function renderStationInsight() {
    const s = riskById(state.selectedStationId);
    if (!s) {
      $('insight-title').textContent = 'Select a station'; $('insight-risk').className = 'risk-pill neutral'; $('insight-risk').textContent = 'No selection';
      $('station-insight').innerHTML = '<div class="empty-state">Select a station from the risk ranking to inspect its forecast, contributing factors and data confidence.</div>'; return;
    }
    $('insight-title').textContent = s.name;
    $('insight-risk').className = `risk-pill ${riskClass(s.risk)}`; $('insight-risk').textContent = riskText(s.risk_type);
    const isSaturation = String(s.risk_type).includes('saturation');
    const eta = isSaturation ? s.minutes_to_full : s.minutes_to_empty;
    const etaValue = eta === null || eta === undefined ? 'Not available' : `${Math.max(0,Math.round(eta))} minutes`;
    const velocity = isSaturation ? s.dock_velocity_per_min : s.bike_velocity_per_min;
    const stock = isSaturation ? s.available_docks : s.available_bikes;
    const syntheticModelCheck = Boolean(state.analytics?.synthetic);
    const forecastConfidenceLabel = s.forecast_risk_eligible ? (s.forecast_confidence || 'Model') : 'Exploratory';
    const modelForecast = s.forecast_available ? `<section class="station-forecast-panel"><div class="forecast-panel-heading"><div><small>${syntheticModelCheck?'MODEL INTEGRATION CHECK':'HISTORICAL DEMAND MODEL'}</small><strong>Next-hour station outlook</strong></div><span class="forecast-tag ${s.forecast_risk_eligible?'':'forecast-tag-caution'}">${escapeHtml(forecastConfidenceLabel)}</span></div><div class="forecast-stats"><div><small>Projected bikes</small><strong>${fmt(s.forecast_bikes_60m,1)}</strong></div><div><small>Projected return docks</small><strong>${fmt(s.forecast_docks_60m,1)}</strong></div><div><small>Empty-bike probability</small><strong>${fmt(Number(s.forecast_empty_probability)*100,1)}%</strong></div><div><small>Full-dock probability</small><strong>${fmt(Number(s.forecast_full_probability)*100,1)}%</strong></div></div><p>${syntheticModelCheck?'Synthetic model fixture only. These values validate C++ inference and UI wiring; they are not real Toronto predictions.': (s.forecast_risk_eligible ? 'Forecast is allocated from network-level predicted departures and arrivals using this station’s training-period hour-of-week profile. The model beat the weekday-hour baseline for both targets on the chronological holdout; holdout RMSE is used as a simplified uncertainty estimate, not a guarantee.' : 'Exploratory forecast only: the model did not beat the weekday-hour baseline for both departures and arrivals. It is displayed for review but does not escalate station risk or drive transfer quantities.')}</p></section>` : `<section class="station-forecast-panel forecast-unavailable"><div class="forecast-panel-heading"><div><small>HISTORICAL DEMAND MODEL</small><strong>Next-hour forecast unavailable</strong></div><span class="forecast-tag">Baseline active</span></div><p>${state.analytics?.forecast_model?.loaded ? 'No matching station-hour profile is available for this station, or its status is not fresh.' : 'No trained historical demand model is loaded. Observed velocity calculations remain available when sufficient snapshots have accumulated.'}</p></section>`;
    $('station-insight').innerHTML = `<div class="insight-lead"><strong>${escapeHtml(s.reason||'No risk explanation available.')}</strong><p>${escapeHtml(s.confidence||'unknown')} confidence · ${escapeHtml(s.data_quality||'unknown')} data · ${state.analytics?.synthetic?'Synthetic demonstration profile':'Timestamped station observations'}</p></div><div class="insight-stats"><div class="insight-stat"><small>${isSaturation?'Available return docks':'Available bikes'}</small><strong>${stock}</strong></div><div class="insight-stat"><small>${isSaturation?'Minutes to full':'Minutes to empty'}</small><strong>${etaValue}</strong></div><div class="insight-stat"><small>15-minute net rate</small><strong>${fmt(isSaturation?s.dock_velocity_15m_per_min:s.bike_velocity_15m_per_min,2)}<small> / min</small></strong></div><div class="insight-stat"><small>30-minute net rate</small><strong>${fmt(isSaturation?s.dock_velocity_30m_per_min:s.bike_velocity_30m_per_min,2)}<small> / min</small></strong></div><div class="insight-stat"><small>Time at zero bikes (24h)</small><strong>${fmt(s.minutes_at_zero_bikes_24h,1)}<small> min</small></strong></div><div class="insight-stat"><small>Time at zero docks (24h)</small><strong>${fmt(s.minutes_at_zero_docks_24h,1)}<small> min</small></strong></div><div class="insight-stat"><small>History coverage</small><strong>${fmt(s.history_coverage_minutes,1)}<small> min</small></strong></div><div class="insight-stat"><small>Observations</small><strong>${fmt(s.history_observations)}</strong></div></div>${modelForecast}<div class="confidence-note">Countdowns are suppressed when station data is stale or history coverage is insufficient. Zero-duration estimates use continuous valid observations; gaps longer than five minutes are excluded. Forecast confidence is based on model validation error, not a guarantee of service outcomes.</div>`;
  }

  function latestDecision(recommendationId) {
    for (let index = state.operatorDecisions.length - 1; index >= 0; index -= 1) {
      if (state.operatorDecisions[index].recommendation_id === recommendationId) return state.operatorDecisions[index];
    }
    return null;
  }

  function renderRecommendations() {
    const recs = Array.isArray(state.analytics?.recommendations) ? state.analytics.recommendations : [];
    $('recommendation-list').innerHTML = recs.length ? recs.map((r,i) => {
      const overflow = r.recommendation_type === 'saturation_overflow';
      const id = r.recommendation_id || `${r.recommendation_type}:${r.donor_station_id}:${r.recipient_station_id}`;
      const decision = latestDecision(id);
      const currentDecision = decision?.decision || '';
      const decisionLabel = currentDecision ? `Latest decision: ${currentDecision}` : 'No operator decision recorded';
      const controls = [['reviewed','Reviewed'],['accepted','Accept'],['declined','Decline']].map(([value,label]) =>
        `<button type="button" class="decision-action ${currentDecision===value?'selected':''}" data-recommendation-id="${escapeHtml(id)}" data-decision="${value}" aria-pressed="${currentDecision===value}" aria-label="${label} recommendation ${i+1}">${label}</button>`).join('');
      return `<article class="recommendation-card"><div class="recommendation-card-head"><span class="recommendation-card-title">${overflow?'Return-capacity overflow':'Bike replenishment'} · ${i+1}</span><span class="risk-pill ${riskClass(r.urgency)}">${escapeHtml(r.urgency||'Advisory')}</span></div><div class="transfer-route"><div class="transfer-node"><small>${overflow?'SOURCE · SATURATED':'DONOR STATION'}</small><strong>${escapeHtml(r.donor_station_name)}</strong><span>${r.bikes_to_move} bikes to move</span></div><div class="transfer-arrow">→</div><div class="transfer-node"><small>${overflow?'RECIPIENT · SPARE DOCKS':'RECIPIENT STATION'}</small><strong>${escapeHtml(r.recipient_station_name)}</strong><span>${r.bikes_to_move} bikes to receive</span></div></div><div class="recommendation-reason">${escapeHtml(r.reason)} Straight-line distance: ${fmt(r.straight_line_distance_km,2)} km · Vehicle capacity: ${Number(r.vehicle_capacity||0)} bikes. Operator review required; routing time is not calculated.</div><div class="recommendation-decision-row"><span class="decision-current">${escapeHtml(decisionLabel)}</span><div class="recommendation-decision-actions">${controls}</div></div></article>`;
    }).join('') : '<div class="empty-state">No donor/recipient pair currently meets the configured inventory and capacity constraints.</div>';
    renderDecisionHistory();
  }

  function renderDecisionHistory() {
    const entries = [...state.operatorDecisions].reverse().slice(0, 8);
    $('decision-history-count').textContent = `${state.operatorDecisions.length} records`;
    $('decision-history-list').innerHTML = entries.length ? entries.map(item => `<div class="decision-history-item"><strong>${escapeHtml(item.decision)}</strong><span>${escapeHtml(item.recommendation_id)}</span><time>${escapeHtml(item.created_at || '')}</time>${item.note ? `<p>${escapeHtml(item.note)}</p>` : ''}</div>`).join('') : '<div class="empty-state">No operator decisions recorded.</div>';
  }

  function currentScenarioExport() {
    const sim = state.simulator || {};
    return {
      name: $('scenario-name')?.value.trim() || 'Current simulator scenario',
      source: 'simulation_synthetic',
      observed_network_source: state.network?.source || 'unavailable',
      observed_snapshot_timestamp: state.network?.updated_at || null,
      exported_at: new Date().toISOString(),
      scenario_active: Boolean(sim.scenario_active),
      target_station_id: sim.target_station_id || '',
      target_station_name: stationById(sim.target_station_id)?.name || '',
      observed_available_bikes: stationById(sim.target_station_id)?.available_bikes ?? null,
      observed_available_docks: stationById(sim.target_station_id)?.available_docks ?? null,
      observed_station_capacity: stationById(sim.target_station_id)?.capacity ?? null,
      base_dock_count: sim.base_dock_count ?? 20,
      additional_docks: sim.additional_docks ?? 0,
      charger_ratio: sim.charger_ratio ?? 0.35,
      demand_multiplier: sim.demand_multiplier ?? 1,
      power_cap_kw: sim.power_cap_kw ?? 2,
      fault_rate_percent: sim.fault_rate_percent ?? 0,
      ambient_temp_c: sim.ambient_temp_c ?? 28,
      metrics: {
        dock_count: sim.dock_count,
        faulted_ports: sim.faulted_ports,
        blocked_bikes: sim.blocked_bikes,
        blocked_docks: sim.blocked_docks,
        unfulfilled_bike_requests: sim.unfulfilled_bike_requests,
        blocked_dock_returns: sim.blocked_dock_returns,
        average_ebike_charge_readiness_percent: sim.average_ebike_charge_readiness_percent,
        power_throttling_events: sim.power_throttling_events,
        power_requested_kw: sim.power_requested_kw,
        power_delivered_kw: sim.power_delivered_kw,
        effective_uptime_percent: sim.effective_uptime_percent
      },
      note: 'Software simulation only. No physical dock, charger, lock, sensor or electrical equipment is connected.'
    };
  }

  function downloadJson(filename, value) {
    const blob = new Blob([JSON.stringify(value, null, 2)], {type:'application/json;charset=utf-8'});
    const url = URL.createObjectURL(blob);
    const anchor = document.createElement('a'); anchor.href = url; anchor.download = filename; anchor.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  function renderScenarioLibrary() {
    const scenarios = [...state.savedScenarios].reverse();
    $('saved-scenario-list').innerHTML = scenarios.length ? scenarios.map(item => {
      const summary = `${item.target_station_name || item.target_station_id || 'No target station'} · ${item.dock_count || '—'} virtual ports · ${item.faulted_ports || 0} isolated faults`;
      return `<article class="saved-scenario-card"><div class="saved-scenario-info"><strong>${escapeHtml(item.name)}</strong><span>${escapeHtml(summary)}</span><small>${escapeHtml(item.created_at || '')} · ${item.scenario_active ? 'Integrated scenario · re-run on load' : 'Configuration · reapply on load'}</small></div><div class="saved-scenario-actions"><button type="button" class="button button-secondary" data-load-scenario="${escapeHtml(item.scenario_id)}" aria-label="Load saved scenario ${escapeHtml(item.name)}">Load</button><button type="button" class="button button-quiet" data-export-scenario="${escapeHtml(item.scenario_id)}" aria-label="Export saved scenario ${escapeHtml(item.name)}">Export JSON</button></div></article>`;
    }).join('') : '<div class="empty-state">No saved scenarios yet. Save a simulator configuration to create a reusable scenario record.</div>';
  }

  function selectedBaseDockCount() {
    const selected = stationById($('target-station')?.value || state.simulator?.target_station_id);
    const capacity = Number(selected?.capacity || 20);
    return Math.max(4, Math.min(100, Math.round(capacity || 20)));
  }

  function renderStationCapacityNote() {
    const selected = stationById($('target-station')?.value || state.simulator?.target_station_id);
    const capacity = selectedBaseDockCount();
    $('station-capacity-note').textContent = selected?.capacity > 0
      ? `Base dock count: ${capacity} published station docks. Additional docks are applied separately.`
      : `Station capacity is not published; simulator uses the ${capacity}-dock baseline assumption.`;
  }

  function renderSimulator() {
    const sim = state.simulator;
    if (!sim) return;
    $('sim-ports').textContent = sim.dock_count ?? '—';
    $('sim-faults').textContent = sim.faulted_ports ?? '—';
    $('sim-faults-foot').textContent = `${sim.blocked_bikes || 0} bikes · ${sim.blocked_docks || 0} return docks blocked`;
    $('sim-unfulfilled').textContent = Number(sim.unfulfilled_bike_requests || 0).toLocaleString();
    $('sim-blocked-returns').textContent = Number(sim.blocked_dock_returns || 0).toLocaleString();
    $('sim-readiness').textContent = sim.average_ebike_charge_readiness_percent === null || sim.average_ebike_charge_readiness_percent === undefined ? '—' : `${fmt(sim.average_ebike_charge_readiness_percent,1)}%`;
    $('sim-readiness-foot').textContent = `${sim.electric_bikes_ready || 0} of ${sim.electric_bikes_in_service || 0} e-bikes at ≥80% SOC`;
    $('sim-throttle-events').textContent = Number(sim.power_throttling_events || 0).toLocaleString();
    $('sim-throttle-foot').textContent = `${sim.throttled_ports || 0} ports throttled now`;
    $('sim-power').textContent = `${fmt(sim.power_delivered_kw,2)} kW`;
    $('sim-power-foot').textContent = `${fmt(sim.power_requested_kw,2)} kW requested · ${fmt(sim.power_cap_kw,1)} kW cap`;
    $('sim-uptime').textContent = `${fmt(sim.effective_uptime_percent,1)}%`;
    const c = sim.controller || {};
    $('ctrl-ticks').textContent = Number(c.tick_count||0).toLocaleString();
    $('ctrl-exec').textContent = `${fmt(c.last_execution_us,1)} µs`;
    $('ctrl-jitter').textContent = `${fmt(c.max_jitter_us,1)} µs`;
    $('ctrl-misses').textContent = Number(c.deadline_misses||0).toLocaleString();
    $('controller-note').textContent = `Period ${c.configured_period_ms||100} ms · Scheduler ${c.scheduler_policy||'unknown'}${c.scheduler_applied?` at priority ${c.scheduler_priority}`:''}. Measurements reflect this ${navigator.userAgent.includes('QNX')?'QNX':'host'} execution environment; host mode does not activate QNX scheduling.`;
    const ports = Array.isArray(sim.ports) ? sim.ports : [];
    $('port-grid').innerHTML = ports.map(p => {
      let cls = 'empty', symbol = '○', label = 'EMPTY READY';
      if (p.state === 'OCCUPIED_LOCKED') { cls='occupied';symbol='●';label='OCCUPIED'; }
      else if (p.state === 'CHARGING_ACTIVE') { cls='charging';symbol='ϟ';label='CHARGING'; }
      else if (p.state === 'CHARGING_THROTTLED') { cls='throttled';symbol='ϟ';label='THROTTLED'; }
      else if (p.state === 'RELEASE_PENDING') { cls='occupied';symbol='↗';label='RELEASE'; }
      else if (p.state === 'FAULT_ISOLATED') { cls='fault';symbol='!';label='FAULT'; }
      return `<button class="port-tile ${cls} ${p.port_id===state.selectedPortId?'selected':''}" data-port="${p.port_id}" title="Port ${p.port_id}: ${p.state}" aria-label="Virtual dock port ${p.port_id}, state ${escapeHtml(p.state)}"><span class="port-number">PORT ${String(p.port_id).padStart(2,'0')}</span><span class="port-symbol">${symbol}</span><span class="port-state-label">${label}</span></button>`;
    }).join('');
    $('port-grid').querySelectorAll('[data-port]').forEach(button => button.addEventListener('click', () => { state.selectedPortId = Number(button.dataset.port); renderSimulator(); }));
    const selected = ports.find(p => p.port_id === state.selectedPortId);
    $('selected-port-label').textContent = selected ? `Port ${selected.port_id} · ${selected.state}${selected.fault ? ` · ${selected.fault}` : ''}` : 'Select a port to inspect it';
    $('simulate-arrival').disabled = !selected || selected.state !== 'EMPTY_READY';
    $('request-release').disabled = !selected || !['OCCUPIED_LOCKED','CHARGING_ACTIVE','CHARGING_THROTTLED'].includes(selected.state);
    $('inject-fault').disabled = !selected || selected.state === 'FAULT_ISOLATED';
    $('clear-fault').disabled = !selected || selected.state !== 'FAULT_ISOLATED';
    $('event-count').textContent = `${(sim.events||[]).length} events`;
    $('sim-events').innerHTML = (sim.events||[]).length ? sim.events.slice(0,8).map(e => `<div class="event-item">${escapeHtml(e)}</div>`).join('') : '<div class="empty-state">No simulator events.</div>';
    const preferredTarget = sim.target_station_id || 'DEMO-009';
    const targetOptions = stations().map(s => `<option value="${escapeHtml(s.station_id)}" ${s.station_id===preferredTarget?'selected':''}>${escapeHtml(s.name)}</option>`).join('');
    if ($('target-station').innerHTML !== targetOptions) $('target-station').innerHTML = targetOptions;
    if (sim.target_station_id && stations().some(s => s.station_id === sim.target_station_id)) $('target-station').value = sim.target_station_id;
    renderStationCapacityNote();
  }

  function renderIntegratedScenario() {
    const i = state.analytics?.integrated_scenario;
    const sim = state.simulator;
    if (!i || !sim) return;
    const active = Boolean(sim.scenario_active || i.active);
    $('integrated-status').className = `risk-pill ${active?'watch':'neutral'}`;
    $('integrated-status').textContent = active ? 'Scenario active' : 'Scenario inactive';
    if (!active) {
      $('integrated-content').innerHTML = '<div class="empty-state">Run the integrated scenario to connect a station forecast, a rebalancing recommendation and an isolated virtual dock fault.</div>'; return;
    }
    const target = stationById(sim.target_station_id);
    const observedBikes = Number(target?.available_bikes ?? i.observed_available_bikes ?? 0);
    const observedDocks = Number(target?.available_docks ?? i.observed_available_docks ?? 0);
    const blockedBikes = Number(sim.blocked_bikes ?? i.blocked_bikes ?? 0);
    const blockedDocks = Number(sim.blocked_docks ?? i.blocked_docks ?? 0);
    const effectiveBikes = Number(i.effective_available_bikes ?? Math.max(0, observedBikes - blockedBikes));
    const effectiveDocks = Number(i.effective_available_docks ?? Math.max(0, observedDocks - blockedDocks));
    const recommendation = (state.analytics?.recommendations||[]).find(r => r.recipient_station_id === sim.target_station_id);
    const multiplier = Number(i.demand_multiplier || sim.demand_multiplier || 1);
    const effectiveBikeVelocity = Number(i.effective_bike_velocity_per_min || 0);
    const effectiveDockVelocity = Number(i.effective_dock_velocity_per_min || 0);
    const riskName = value => ({none:'Normal',watch_depletion:'Watch · depletion',critical_depletion:'Critical · depletion',watch_saturation:'Watch · saturation',critical_saturation:'Critical · saturation',unavailable:'Unavailable',insufficient_data:'Insufficient data'}[value] || value || 'Unknown');
    $('integrated-content').innerHTML = `<div class="integrated-grid"><div class="integrated-stat"><small>Target station</small><strong style="font-size:13px">${escapeHtml(target?.name||sim.target_station_id)}</strong></div><div class="integrated-stat"><small>Observed rentable bikes</small><strong>${observedBikes}</strong></div><div class="integrated-stat"><small>Scenario-effective bikes</small><strong>${effectiveBikes}</strong></div><div class="integrated-stat"><small>Observed return docks</small><strong>${observedDocks}</strong></div></div><div class="integrated-grid integrated-grid-secondary"><div class="integrated-stat"><small>Scenario-effective return docks</small><strong>${effectiveDocks}</strong></div><div class="integrated-stat"><small>Virtual bikes blocked</small><strong>${blockedBikes}</strong></div><div class="integrated-stat"><small>Virtual return docks blocked</small><strong>${blockedDocks}</strong></div><div class="integrated-stat"><small>Demand stress</small><strong>${multiplier.toFixed(1)}×</strong></div></div><div class="integrated-grid integrated-grid-secondary"><div class="integrated-stat"><small>Bike risk before</small><strong>${escapeHtml(riskName(i.bike_risk_before))}</strong></div><div class="integrated-stat"><small>Bike risk after</small><strong>${escapeHtml(riskName(i.bike_risk_after))}</strong></div><div class="integrated-stat"><small>Return risk before</small><strong>${escapeHtml(riskName(i.dock_risk_before))}</strong></div><div class="integrated-stat"><small>Return risk after</small><strong>${escapeHtml(riskName(i.dock_risk_after))}</strong></div></div><div class="integrated-explanation">The original station snapshot remains unchanged. The simulator applies ${blockedBikes} virtual bike-capacity fault(s) and ${blockedDocks} virtual return-dock fault(s). The scenario applies the ${multiplier.toFixed(1)}× demand multiplier to the modelled rate (${effectiveBikeVelocity.toFixed(2)} bikes/min and ${effectiveDockVelocity.toFixed(2)} docks/min). ${i.forecast_available ? `${state.analytics?.synthetic?'The synthetic model check projects':'The trained demand model projects'} bikes ${fmt(i.forecast_bikes_60m_before,1)} → ${fmt(i.forecast_bikes_60m_after,1)} and return docks ${fmt(i.forecast_docks_60m_before,1)} → ${fmt(i.forecast_docks_60m_after,1)} over the next hour. Empty-bike probability changes ${fmt(Number(i.forecast_empty_probability_before)*100,1)}% → ${fmt(Number(i.forecast_empty_probability_after)*100,1)}%; full-dock probability changes ${fmt(Number(i.forecast_full_probability_before)*100,1)}% → ${fmt(Number(i.forecast_full_probability_after)*100,1)}%.` : 'A trained station-level demand forecast is not available for this station; the scenario uses observed velocity baseline only.'} ${recommendation ? `The operations engine recommends moving ${recommendation.bikes_to_move} bikes from ${escapeHtml(recommendation.donor_station_name)} to this station.` : 'No matching depletion-replenishment recommendation currently satisfies the optimizer constraints.'} All port, fault, inventory-overlay and charging impacts are simulated; observed GBFS inventory is not changed.</div>`;
  }

  function updateControlLabels() {
    $('additional-docks-value').textContent = $('additional-docks').value;
    $('charger-ratio-value').textContent = `${$('charger-ratio').value}%`;
    $('demand-multiplier-value').textContent = `${Number($('demand-multiplier').value).toFixed(1)}×`;
    $('power-cap-value').textContent = `${Number($('power-cap').value).toFixed(1)} kW`;
    $('fault-rate-value').textContent = `${$('fault-rate').value}%`;
    $('ambient-temp-value').textContent = `${$('ambient-temp').value}°C`;
  }

  function csvDownload(filename, rows) {
    const text = rows.map(row => row.map(value => `"${String(value??'').replace(/"/g,'""')}"`).join(',')).join('\n');
    const blob = new Blob([text], {type:'text/csv;charset=utf-8'});
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a'); a.href=url; a.download=filename; a.click(); URL.revokeObjectURL(url);
  }

  document.querySelectorAll('.nav-tab').forEach(tab => tab.addEventListener('click', () => setView(tab.dataset.view)));
  document.querySelectorAll('[data-goto]').forEach(button => button.addEventListener('click', () => setView(button.dataset.goto)));
  $('refresh-button').addEventListener('click', () => refresh());
  $('station-search').addEventListener('input', e => { state.search=e.target.value; renderStationTable(); });
  $('station-filter').addEventListener('change', e => { state.stationFilter=e.target.value; renderStationTable(); });
  $('risk-type-filter').addEventListener('change', e => { state.riskTypeFilter=e.target.value; renderOperations(); });
  $('target-station').addEventListener('change', renderStationCapacityNote);
  document.querySelectorAll('.range-button').forEach(b => b.addEventListener('click', () => { state.trendRange=b.dataset.range; document.querySelectorAll('.range-button').forEach(x=>x.classList.toggle('active',x===b)); renderTrend(); }));
  ['additional-docks','charger-ratio','demand-multiplier','power-cap','fault-rate','ambient-temp'].forEach(id => $(id).addEventListener('input', updateControlLabels));
  $('apply-config').addEventListener('click', async () => {
    try {
      await postCommand({action:'configure',base_dock_count:selectedBaseDockCount(),additional_docks:Number($('additional-docks').value),charger_ratio:Number($('charger-ratio').value)/100,demand_multiplier:Number($('demand-multiplier').value),power_cap_kw:Number($('power-cap').value),fault_rate_percent:Number($('fault-rate').value),ambient_temp_c:Number($('ambient-temp').value)});
      toast('Simulator configuration applied.');
    } catch(e) { toast(e.message,'error'); }
  });
  $('run-integrated-scenario').addEventListener('click', async () => {
    try {
      await postCommand({action:'run_signature_scenario',station_id:$('target-station').value,base_dock_count:selectedBaseDockCount(),additional_docks:Number($('additional-docks').value),charger_ratio:Number($('charger-ratio').value)/100,demand_multiplier:Number($('demand-multiplier').value),power_cap_kw:Number($('power-cap').value),fault_rate_percent:Number($('fault-rate').value),ambient_temp_c:Number($('ambient-temp').value)});
      toast('Integrated predictive-fault scenario started.');
      setView('simulator');
    } catch(e) { toast(e.message,'error'); }
  });
  $('reset-simulator').addEventListener('click', async () => {
    try { await postCommand({action:'reset'}); $('demand-multiplier').value='3'; $('fault-rate').value='20'; updateControlLabels(); toast('Simulator reset; signature scenario preset retained.'); }
    catch(e) { toast(e.message,'error'); }
  });
  $('simulate-rental-request').addEventListener('click', async () => {
    try { await postCommand({action:'simulate_rental_request'}); toast('Virtual rental request processed.'); }
    catch(e) { toast(e.message,'error'); }
  });
  $('simulate-dock-return-request').addEventListener('click', async () => {
    try { await postCommand({action:'simulate_dock_return'}); toast('Virtual dock return request processed.'); }
    catch(e) { toast(e.message,'error'); }
  });
  $('simulate-arrival').addEventListener('click', async () => {
    try { await postCommand({action:'simulate_arrival',port_id:state.selectedPortId}); toast(`Virtual bike accepted at port ${state.selectedPortId}.`); }
    catch(e) { toast(e.message,'error'); }
  });
  $('request-release').addEventListener('click', async () => {
    try { await postCommand({action:'request_release',port_id:state.selectedPortId}); toast(`Release requested at port ${state.selectedPortId}.`); }
    catch(e) { toast(e.message,'error'); }
  });
  $('inject-fault').addEventListener('click', async () => {
    try { await postCommand({action:'inject_fault',port_id:state.selectedPortId,fault:'jammed_latch'}); toast(`Port ${state.selectedPortId} isolated.`); }
    catch(e) { toast(e.message,'error'); }
  });
  $('clear-fault').addEventListener('click', async () => {
    try { await postCommand({action:'clear_fault',port_id:state.selectedPortId}); toast(`Port ${state.selectedPortId} fault cleared.`); }
    catch(e) { toast(e.message,'error'); }
  });
  $('overview-export').addEventListener('click', () => {
    const rows=[['station_id','name','region','available_bikes','available_docks','capacity','source'],...stations().map(s=>[s.station_id,s.name,s.region,s.available_bikes,s.available_docks,s.capacity,state.network?.source])];
    csvDownload('bike-station-network.csv',rows);
  });
  $('operations-export').addEventListener('click', () => {
    const rows=[['station_id','name','risk','risk_type','available_bikes','available_docks','bike_velocity_per_min','dock_velocity_per_min','minutes_to_empty','minutes_to_full','confidence'],...analyticsStations().map(s=>[s.station_id,s.name,s.risk,s.risk_type,s.available_bikes,s.available_docks,s.bike_velocity_per_min,s.dock_velocity_per_min,s.minutes_to_empty,s.minutes_to_full,s.confidence])];
    csvDownload('bike-station-risk-analysis.csv',rows);
  });

  $('recommendation-list').addEventListener('click', async event => {
    const button = event.target.closest('button[data-recommendation-id][data-decision]');
    if (!button) return;
    button.disabled = true;
    try {
      const result = await api('/api/v1/recommendation-decisions', {method:'POST', body:JSON.stringify({recommendation_id:button.dataset.recommendationId, decision:button.dataset.decision})});
      if (!result.ok) throw new Error(result.error || 'Decision was not saved.');
      state.operatorDecisions = await api('/api/v1/recommendation-decisions');
      renderRecommendations();
      toast(`Recommendation marked ${button.dataset.decision}.`);
    } catch (error) { toast(error.message, 'error'); }
    finally { button.disabled = false; }
  });

  $('save-current-scenario').addEventListener('click', async () => {
    const name = $('scenario-name').value.trim();
    if (!name) { toast('Enter a scenario name before saving.', 'error'); $('scenario-name').focus(); return; }
    try {
      const result = await api('/api/v1/scenarios/save', {method:'POST', body:JSON.stringify({name})});
      if (!result.ok) throw new Error(result.error || 'Scenario could not be saved.');
      state.savedScenarios = await api('/api/v1/scenarios');
      renderScenarioLibrary();
      toast(`Saved scenario: ${result.name}`);
    } catch (error) { toast(error.message, 'error'); }
  });

  $('saved-scenario-list').addEventListener('click', async event => {
    const loadButton = event.target.closest('button[data-load-scenario]');
    const exportButton = event.target.closest('button[data-export-scenario]');
    if (exportButton) {
      const scenario = state.savedScenarios.find(item => item.scenario_id === exportButton.dataset.exportScenario);
      if (scenario) downloadJson(`${scenario.scenario_id}.json`, scenario);
      return;
    }
    if (!loadButton) return;
    loadButton.disabled = true;
    try {
      const result = await api('/api/v1/scenarios/load', {method:'POST', body:JSON.stringify({scenario_id:loadButton.dataset.loadScenario})});
      if (!result.ok) throw new Error(result.error || 'Scenario could not be loaded.');
      const commandId = Number(result.simulator_command?.command_id || 0);
      if (commandId) {
        let applied = false;
        for (let attempt = 0; attempt < 24; attempt += 1) {
          await new Promise(resolve => setTimeout(resolve, 60));
          const current = await api('/api/v1/simulator');
          if (Number(current.last_command_id || 0) >= commandId) {
            if (Number(current.last_command_id) === commandId && current.last_command_status === 'rejected') throw new Error(current.last_command_message || 'Simulator rejected the saved scenario.');
            applied = true; break;
          }
        }
        if (!applied) throw new Error('The controller did not acknowledge the saved scenario.');
      }
      await refresh();
      const saved = state.savedScenarios.find(item => item.scenario_id === loadButton.dataset.loadScenario);
      if (saved) {
        $('scenario-name').value = saved.name;
        if (saved.target_station_id && stationById(saved.target_station_id)) $('target-station').value = saved.target_station_id;
        $('additional-docks').value = String(saved.additional_docks ?? 0);
        $('charger-ratio').value = String(Math.round(Number(saved.charger_ratio ?? 0.35) * 100));
        $('demand-multiplier').value = String(saved.demand_multiplier ?? 1);
        $('power-cap').value = String(saved.power_cap_kw ?? 2);
        $('fault-rate').value = String(saved.fault_rate_percent ?? 0);
        $('ambient-temp').value = String(saved.ambient_temp_c ?? 28);
        updateControlLabels();
        renderStationCapacityNote();
      }
      toast(saved?.scenario_active ? 'Saved configuration applied; virtual scenario re-run.' : 'Saved simulator configuration applied.');
    } catch (error) { toast(error.message, 'error'); }
    finally { loadButton.disabled = false; }
  });

  $('export-current-scenario-json').addEventListener('click', () => {
    downloadJson('bike-station-current-scenario.json', currentScenarioExport());
  });
  $('export-current-scenario-csv').addEventListener('click', () => {
    const scenario = currentScenarioExport();
    const rows = [['field','value'], ...Object.entries(scenario).filter(([key,value]) => key !== 'metrics' && typeof value !== 'object').map(([key,value]) => [key,value]), ...Object.entries(scenario.metrics).map(([key,value]) => [`metrics.${key}`,value])];
    csvDownload('bike-station-current-scenario.csv', rows);
  });

  updateControlLabels();
  refresh();
  setInterval(refresh, 2200);
})();
