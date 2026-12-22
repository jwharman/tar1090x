// Airline names and colours, for the airport board (board.js) and the flight log (flightlog.js).
'use strict';

// ---- airlines: the three-letter ICAO prefix of a callsign ----------------------------
const AIRLINES = {
    AAL: ['American', '#c8cdd4'], UAL: ['United', '#5b8cff'], DAL: ['Delta', '#e3485b'], SWA: ['Southwest', '#ffbf27'],
    ASA: ['Alaska', '#3fb3d6'], JBU: ['JetBlue', '#4f7cff'], NKS: ['Spirit', '#ffe600'], FFT: ['Frontier', '#36b37e'],
    AAY: ['Allegiant', '#f7a823'], SCX: ['Sun Country', '#ff8c2b'], MXY: ['Breeze', '#7fd3f7'], HAL: ['Hawaiian', '#c17ad8'],
    SKW: ['SkyWest', '#9db4d8'], ENY: ['Envoy', '#b9c2cf'], RPA: ['Republic', '#8fa8d6'], JIA: ['PSA', '#b9c2cf'],
    EDV: ['Endeavor', '#e3485b'], PDT: ['Piedmont', '#b9c2cf'], GJS: ['GoJet', '#5b8cff'], ASH: ['Mesa', '#5b8cff'],
    QXE: ['Horizon', '#3fb3d6'], CPZ: ['Compass', '#e3485b'], AWI: ['Air Wisconsin', '#b9c2cf'], UCA: ['CommuteAir', '#5b8cff'],
    FDX: ['FedEx', '#9b6bff'], UPS: ['UPS', '#c9a26b'], GTI: ['Atlas', '#8fa8d6'], ABX: ['ABX Air', '#8fa8d6'], ATN: ['ATI', '#8fa8d6'],
    PAC: ['Polar', '#8fa8d6'], CKS: ['Kalitta', '#e3485b'], SOO: ['Southern Air', '#8fa8d6'], AJT: ['Amerijet', '#8fa8d6'],
    EJA: ['NetJets', '#d4d9e0'], LXJ: ['Flexjet', '#d4d9e0'], XOJ: ['XO', '#d4d9e0'], JRE: ['JetReady', '#d4d9e0'], TWY: ['Solairus', '#d4d9e0'],
    VJA: ['VistaJet', '#e3485b'], WUP: ['Wheels Up', '#3fb3d6'], JSX: ['JSX', '#d4d9e0'], KFS: ['Kalitta Charters', '#d4d9e0'],
    RCH: ['USAF AMC', '#a3b86c'], CNV: ['US Navy', '#a3b86c'], PAT: ['US Army', '#a3b86c'],
    ACA: ['Air Canada', '#e3485b'], WJA: ['WestJet', '#3fb3d6'], AMX: ['Aeromexico', '#5b8cff'], VOI: ['Volaris', '#c17ad8'],
    VIV: ['Viva', '#36b37e'], BAW: ['British Airways', '#5b8cff'], DLH: ['Lufthansa', '#ffbf27'], AFR: ['Air France', '#5b8cff'],
    KLM: ['KLM', '#3fb3d6'], UAE: ['Emirates', '#e3485b'], QTR: ['Qatar', '#a0517a'], JAL: ['JAL', '#e3485b'], ANA: ['ANA', '#5b8cff'],
    CPA: ['Cathay', '#36b37e'], KAL: ['Korean Air', '#3fb3d6'], CFS: ['Empire', '#8fa8d6'], MTN: ['Mountain Air Cargo', '#8fa8d6'],
    SWQ: ['Swift Air', '#8fa8d6'], DWA: ['Draken', '#a3b86c'],
};
function airline(cs) {
    const m = /^([A-Z]{3})\d/.exec(cs || '');
    return m && AIRLINES[m[1]] ? { code: m[1], name: AIRLINES[m[1]][0], col: AIRLINES[m[1]][1] } : null;
}
