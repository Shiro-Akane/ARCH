"""Real initializer routing, native mapping and bounded field/AMR contracts.

Reuse maintained case-inspection inputs; no second production parameter catalog.
These tests do not certify evolution or scientific convergence.
"""
import hashlib
import json
import math
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile
import unittest

ARCH, ROOT = map(lambda x: Path(x).resolve(), sys.argv[1:3])
del sys.argv[1:3]
_saved = sys.argv[:]
try:
    sys.argv = ["fixture", str(ARCH), str(ROOT)]
    _fixtures = runpy.run_path(str(ROOT/"tests/api/inspection/test_case_inspection.py"))
finally:
    sys.argv = _saved
CASES, edit, COMMON = (_fixtures[k] for k in ("CASES", "edit", "COMMON"))
ENV = dict(os.environ, OMP_NUM_THREADS="1", CUDA_VISIBLE_DEVICES="")

class FullInitialPreview(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="arch-full-initial-")
        self.addCleanup(self.temp.cleanup)
        self.cwd = Path(self.temp.name)

    def call(self, case, text, *options, command="--preview", code=0):
        before = list(self.cwd.rglob("*"))
        run = subprocess.run([str(ARCH), command, case, "--config-stdin",
                              "--request-id", "unsaved-full", *options],
                             input=text.encode('utf-8'), capture_output=True, cwd=self.cwd,
                             env=ENV, timeout=360)
        self.assertEqual(run.returncode, code, (case, run.stdout[-6000:], run.stderr))
        obj = json.loads(run.stdout)
        self.assertEqual(obj["identity"]["configRevision"], hashlib.sha256(text.encode()).hexdigest())
        self.assertEqual(obj["identity"]["requestId"], "unsaved-full")
        self.assertEqual(before, list(self.cwd.rglob("*")), "init-only creates no output")
        self.assertEqual(obj["execution"]["timeStepping"], "not_executed")
        return obj

    def test_every_maintained_model_field_and_root_mesh(self):
        registry = json.loads(subprocess.check_output([str(ARCH), "--list-cases"], cwd=self.cwd, env=ENV))
        caps = json.loads(subprocess.check_output([str(ARCH), "--preview-capabilities"], cwd=self.cwd, env=ENV))
        rows = {v["caseId"]: v for v in registry["cases"]}
        self.assertEqual({name for name, row in rows.items() if row["initialFieldPreview"]},
                         set(CASES), "approved models need maintained coverage inputs")
        for name in rows.keys() - CASES.keys():
            self.assertEqual(rows[name]["previewDimensions"], [])
            self.assertFalse(rows[name]["initialAmrPreview"])
        advertised = {v["caseId"]: v for v in caps["modelCapabilities"]}
        self.assertEqual(set(advertised), set(CASES))
        for name in ("BurnGradient", "BurnOneZone"):
            self.assertEqual(advertised[name]["maxFields"], 8 if "SrWave" in advertised else 6)
        for case, (_, text) in CASES.items():
            with self.subTest(case=case):
                inspected = self.call(case, text, command="--inspect-case")
                dim = inspected["state"]["grid"]["dimension"]
                self.assertIn(dim, rows[case]["previewDimensions"])
                options = ["--samples", "2"] if dim == 1 else [
                    v for axis in range(1, dim+1) for v in (f"--samples-x{axis}", "2")]
                response = self.call(case, text, *options)
                data = response["data"]
                self.assertEqual(data["sampling"]["shape"], [2]*dim)
                self.assertEqual(data["sampling"]["count"], 2**dim)
                self.assertEqual(len(data["fields"]), 8 if case=="SrWave" else 5+dim)
                self.assertLessEqual(len(data["fields"]), advertised[case]["maxFields"])
                self.assertTrue({field["key"] for field in data["fields"]} <= set(advertised[case]["fields"]))
                self.assertEqual(len(data["axes"]), dim)
                self.assertEqual(response["state"]["species"], inspected["state"]["species"])
                fields = {f["key"]: f["values"] for f in data["fields"]}
                for values in fields.values():
                    self.assertEqual(len(values), 2**dim)
                    self.assertTrue(all(math.isfinite(v) for v in values))
                # Field bin centers match the inspection quarter/three-quarter
                # subset, so this checks routing and index order independently.
                for k in range(2 if dim == 3 else 1):
                    for j in range(2 if dim >= 2 else 1):
                        for i in range(2):
                            index = (k*(2 if dim >= 2 else 1)+j)*2+i
                            probe_index = (2*k*(3 if dim >= 2 else 1)+2*j)*3+2*i
                            raw = {f["key"]: f for f in inspected["data"]["samples"][probe_index]["fields"]}
                            for key in ("DENS", "PRES", "TEMP", "VELX", "VELY", "VELZ"):
                                if key in fields and raw[key]["consumedByConversion"]:
                                    self.assertTrue(math.isclose(fields[key][index], raw[key]["value"],
                                                                 rel_tol=2e-13, abs_tol=1e-14), (case,key,index))
                if case in ("JeansWave", "SmoothAdvection", "ExternalGravity"):
                    self.assertEqual(response["state"]["species"], [])
                if case == "BurnOneZone":
                    self.assertEqual(data["coordinates"]["representation"], "uniform-state")
                root_text = edit(text, nblockx1=1, nblockx2=int(dim>=2),
                                 nblockx3=int(dim==3), lrefinemin=0, lrefinemax=0, max_blocks=8)
                mesh = self.call(case, root_text, "--mesh-max-blocks", "8",
                                 "--mesh-memory-mib", "256", command="--preview-amr")
                self.assertEqual(mesh["status"], "ok")
                self.assertEqual(mesh["data"]["leafCount"], 1)
                self.assertEqual(len(mesh["data"]["leaves"][0]["lower"]), dim)
                self.assertNotIn("fields", mesh["data"])

    def test_user_boundary_cases_native_geometry_and_dimensions(self):
        # Both registration forms must bind their compiled physical callbacks
        # before filling the initial mesh, across their advertised native axes.
        for case in ('UserBoundary', 'UserGravity'):
            for geometry in ('cartesian', 'cylindrical', 'spherical'):
                for dim in (1, 2, 3):
                    with self.subTest(case=case, geometry=geometry, dimension=dim):
                        text = edit(CASES[case][1], geometry=geometry, nblockx1=1,
                                    nblockx2=int(dim>=2), nblockx3=int(dim==3),
                                    x1_min=1, x1_max=2, x2_min=.2, x2_max=.8,
                                    x3_min=.3, x3_max=.9, max_blocks=8,
                                    lrefinemin=0, lrefinemax=0,
                                    **{f'x{axis}{side}_boundary_type': 'user'
                                       for axis in range(1, dim+1) for side in ('l','r')})
                        options = ['--samples', '2'] if dim == 1 else [
                            v for axis in range(1, dim+1) for v in (f'--samples-x{axis}', '2')]
                        field = self.call(case, text, *options)
                        self.assertEqual(field['data']['sampling']['shape'], [2]*dim)
                        values = {f['key']:f['values'] for f in field['data']['fields']}
                        self.assertEqual(values['DENS'], [1]*2**dim)
                        self.assertEqual(values['PRES'], [1]*2**dim)
                        self.assertEqual(values['VELX'], [0]*2**dim)
                        mesh = self.call(case, text, '--mesh-max-blocks', '8',
                                         '--mesh-memory-mib', '256', command='--preview-amr')
                        self.assertEqual(mesh['status'], 'ok')
                        self.assertEqual(mesh['data']['leafCount'], 1)
                        self.assertEqual(len(mesh['data']['leaves'][0]['lower']), dim)

    def test_three_dimensional_representative_models_and_curved_reference_inputs(self):
        payloads = [(case, text) for case, (_, text) in CASES.items()
                    if case in ("Sedov", "RT", "GravityBox")]
        for geometry in ("cartesian", "cylindrical", "spherical"):
            path = ROOT/f"simulation/SNIaCoupled/SNIaCoupled_3d_{geometry}_amr.par"
            text = path.read_text().replace("EOS_toolkit/tables/helmholtz/helm_table.dat",
                                           str(ROOT/"EOS_toolkit/tables/helmholtz/helm_table.dat"))
            payloads.append(("SNIaCoupled", text))
        for case, text in payloads:
            with self.subTest(case=case, config=text):
                # The 1D GravityBox file has no inactive-axis bounds/centres.
                # Make a fully explicit periodic cube with the same x1 extent;
                # this fixture checks initialization, not a new evolution budget.
                if case == "GravityBox":
                    text = edit(text, x2_min=0, x2_max=1e8, x3_min=0, x3_max=1e8,
                                center_y=5e7, center_z=5e7)
                text = edit(text, nblockx1=1, nblockx2=1, nblockx3=1,
                            max_blocks=8, lrefinemin=0, lrefinemax=0)
                result = self.call(case, text, "--samples-x1", "5",
                                   "--samples-x2", "3", "--samples-x3", "2")
                self.assertEqual(result["data"]["dimension"], 3)
                self.assertEqual(result["data"]["sampling"]["shape"], [2, 3, 5])
                self.assertEqual(len(result["data"]["fields"]), 8)
                mesh = self.call(case, text, "--mesh-max-blocks", "8",
                                 "--mesh-memory-mib", "256", command="--preview-amr")
                self.assertEqual(mesh["status"], "ok")
                self.assertEqual(mesh["data"]["leafCount"], 1)
                leaf = mesh["data"]["leaves"][0]
                self.assertEqual(len(leaf["lower"]), 3)
                self.assertEqual(leaf["cellShape"], [16, 16, 16])

    def gaussian(self, geometry="cartesian", dim=3):
        return edit(COMMON, geometry=geometry, nblockx1=1, nblockx2=int(dim>=2),
                    nblockx3=int(dim==3), max_blocks=8, lrefinemin=0, lrefinemax=0,
                    x1_min=.2, x1_max=1, x2_min=.3, x2_max=2.5, x3_min=-.4, x3_max=1.5,
                    rho0=2, p0=3, amp=.2, width=1, xc=.4,
                    yc=.1, zc=.3,
                    pressure_amplitude=.7, u_amplitude=.2, v_amplitude=.3,
                    w_amplitude=.4, gas_cv=1)

    def test_non_cubic_native_mapping(self):
        for geometry in ("cartesian", "spherical", "cylindrical"):
            with self.subTest(geometry=geometry):
                result = self.call("Gaussian", self.gaussian(geometry),
                                   "--samples-x1", "5", "--samples-x2", "3", "--samples-x3", "2")
                data = result["data"]
                self.assertEqual(data["kind"], "volume")
                self.assertEqual(data["sampling"]["shape"], [2,3,5])
                self.assertEqual(data["sampling"]["order"], "x1-fastest")
                self.assertEqual(data["coordinates"]["velocityBasis"], "native-orthonormal")
                axes = [a["values"] for a in data["axes"]]
                self.assertEqual([a["unit"] for a in data["axes"]],
                                 {"cartesian":["cm","cm","cm"],"spherical":["cm","rad","rad"],
                                  "cylindrical":["cm","cm","rad"]}[geometry])
                if geometry != "cartesian":
                    native_names = [axis["nativeName"] for axis in data["coordinates"]["metadata"]["axes"]]
                    by_key = {f["key"]: f for f in data["fields"]}
                    for axis,key in enumerate(("VELX","VELY","VELZ")):
                        self.assertEqual(by_key[key]["displayName"], f"Native {native_names[axis]} velocity")
                fields = {f["key"]:f["values"] for f in data["fields"]}
                for k,c in enumerate(axes[2]):
                    for j,b in enumerate(axes[1]):
                        for i,a in enumerate(axes[0]):
                            if geometry == "spherical":
                                x,y,z = a*math.sin(b)*math.cos(c), a*math.sin(b)*math.sin(c), a*math.cos(b)
                            elif geometry == "cylindrical":
                                x,y,z = a*math.cos(c), a*math.sin(c), b
                            else:
                                x,y,z = a,b,c
                            pulse = math.exp(-((x-.4)**2+(y-.1)**2+(z-.3)**2))
                            index = (k*3+j)*5+i
                            for key,value in {"DENS":2,"PRES":3*(1+.7*pulse),
                                              "VELX":.2*pulse,"VELY":.3*pulse,"VELZ":.4*pulse}.items():
                                self.assertTrue(math.isclose(fields[key][index], value,
                                                             rel_tol=2e-13,abs_tol=1e-14), (geometry,key,index))

    def test_curved_inactive_coordinates_and_mesh_units(self):
        caps = json.loads(subprocess.check_output([str(ARCH), "--preview-capabilities"], cwd=self.cwd, env=ENV))
        sampling = caps["extensions"]["initialSampling"]
        self.assertEqual(sampling["fieldCountByDimension"], [6, 7, 8])
        self.assertEqual(sampling["fieldCountByGeometry"]["cartesian"], sampling["fieldCountByDimension"])
        for geometry in ("spherical", "cylindrical"):
            for dim in (1,2):
                text = self.gaussian(geometry,dim)
                options = ["--samples","3"] if dim == 1 else ["--samples-x1","3","--samples-x2","2"]
                result = self.call("Gaussian",text,*options)
                self.assertEqual(len(result["data"]["fields"]), sampling["fieldCountByGeometry"][geometry][dim-1])
                fixed = {v["name"]:v for v in result["data"]["sampling"]["fixedCoordinates"]}
                if geometry == "spherical":
                    self.assertEqual(fixed["theta"]["unit"],"rad")
                    self.assertAlmostEqual(fixed["theta"]["value"],math.pi/2)
                    if dim == 1: self.assertEqual(fixed["phi"]["value"],0)
                else:
                    self.assertEqual(fixed["phi_cy"]["value"],0)
                    self.assertEqual(fixed["phi_cy"]["unit"],"rad")
                    if dim == 1: self.assertEqual(fixed["z_cy"]["value"],0)
                    else:
                        self.assertNotIn("z_cy",fixed)
                        self.assertEqual(len(result["data"]["fields"]),8)
                        self.assertEqual(result["data"]["coordinates"]["metadata"]["chart"],"cylindrical-rz-pwc")
                        fields={f["key"]:f["values"] for f in result["data"]["fields"]}
                        r,z=[a["values"] for a in result["data"]["axes"]]
                        for j,axial in enumerate(z):
                            for i,radius in enumerate(r):
                                pulse=math.exp(-((radius-.4)**2+.1**2+(axial-.3)**2))
                                for key,amplitude in (("VELX",.2),("VELY",.3),("VELZ",.4)):
                                    self.assertTrue(math.isclose(fields[key][j*len(r)+i],amplitude*pulse,
                                                                 rel_tol=2e-13,abs_tol=1e-14),(key,radius,axial))
                mesh = self.call("Gaussian",text,"--mesh-max-blocks","8",
                                 "--mesh-memory-mib","256",command="--preview-amr")
                self.assertIsNone(mesh["data"]["unit"])
                self.assertEqual(mesh["data"]["coordinates"]["basis"],"native-grid")

    def meridional_gravity_profile(self, case):
        source = ("simulation/GravityBox/GravityBox.par" if case == "GravityBox"
                  else "simulation/SNIaCoupled/SNIaCoupled_3d_cylindrical_amr.par")
        width = "width" if case == "GravityBox" else "hotspot_width"
        values={width:.1}
        if case=="SNIaCoupled":
            values["eos_table_path"]=str(ROOT/"EOS_toolkit/tables/helmholtz/helm_table.dat")
        return edit((ROOT/source).read_text(), geometry="cylindrical",
                    nblockx1=1, nblockx2=1, nblockx3=0, max_blocks=32,
                    x1_min=.5, x1_max=1.5, x2_min=-.5, x2_max=.5,
                    x1l_boundary_type="reflecting", x1r_boundary_type="reflecting",
                    x2l_boundary_type="reflecting", x2r_boundary_type="reflecting",
                    gravity_boundary="isolated", lrefinemin=0, lrefinemax=0,
                    center_x=.75, center_y=0, center_z=.18, **values)

    def test_meridional_gravity_profiles_keep_the_shifted_axial_centre(self):
        for case in ("GravityBox", "SNIaCoupled"):
            with self.subTest(case=case):
                result=self.call(case,self.meridional_gravity_profile(case),
                                 "--samples-x1","3","--samples-x2","3")
                fields={f["key"]:f["values"] for f in result["data"]["fields"]}
                radii,axial=[a["values"] for a in result["data"]["axes"]]
                amplitude=.001 if case=="GravityBox" else .05
                for j,z in enumerate(axial):
                    for i,r in enumerate(radii):
                        # Independent sigma=.1 meridional Gaussian, not the
                        # producer's PointCoords/profile-dimension selection.
                        pulse=math.exp(-.5*(((r-.75)/.1)**2+((z-.18)/.1)**2))
                        index=j*len(radii)+i
                        self.assertTrue(math.isclose(fields["DENS"][index],1e7*(1+amplitude*pulse),
                                                     rel_tol=2e-13,abs_tol=1e-14),(case,r,z))
                        temperature=1e7 if case=="GravityBox" else 1e9+2e9*pulse
                        # Keep the EOS reference budget separately from sampling.
                        self.assertTrue(math.isclose(fields["TEMP"][index],temperature,
                                                     rel_tol=2e-12,abs_tol=0),(case,r,z))
                self.assertNotEqual(fields["DENS"][:3],fields["DENS"][-3:])
                mixed=self.call(case,edit(self.meridional_gravity_profile(case),geometry="CyLiNdRiCaL"),
                                "--samples-x1","3","--samples-x2","3")
                self.assertEqual(mixed["data"]["fields"],result["data"]["fields"])

    def test_meridional_gravity_centres_are_explicit_and_axisymmetric(self):
        options=("--samples-x1","3","--samples-x2","3")
        for case in ("GravityBox","SNIaCoupled"):
            with self.subTest(case=case):
                text=self.meridional_gravity_profile(case)
                missing=re.sub(r"^center_z\s*=.*\n?","",text,flags=re.M)
                result=self.call(case,missing,*options,code=3)
                # Preview wraps typed configuration diagnostics in its own error
                # envelope; the missing-input code and actual key must survive.
                self.assertIn("MISSING_PARAMETER",str(result["diagnostics"]))
                self.assertIn("center_z",str(result["diagnostics"]))
                result=self.call(case,edit(self.meridional_gravity_profile(case),center_y=.1),
                                 *options,code=5)
                self.assertIn("requires center_y=0",str(result["diagnostics"]))

    def test_cylindrical_phi_refinement_reaches_the_real_amr_executor(self):
        text=edit(self.gaussian("cylindrical",2),lrefinemax=1,max_blocks=64,
                  refine_var="VELZ",refine_threshold=.02,derefine_threshold=.001)
        mesh=self.call("Gaussian",text,"--mesh-max-blocks","64","--mesh-memory-mib","256",command="--preview-amr")
        self.assertGreater(mesh["data"]["leafCount"],1)
        self.assertTrue(any(leaf["level"]==1 for leaf in mesh["data"]["leaves"]))

    def test_limits_and_unapproved_domains(self):
        for options in [
            ["--samples","8"],["--samples-x1","3","--samples-x2","3"],
            ["--samples-x1","64","--samples-x2","64","--samples-x3","64"],
            ["--samples-x1","3","--samples-x2","3","--samples-x3","65"]]:
            result = self.call("Gaussian",self.gaussian(),*options,code=2)
            self.assertIsNone(result["data"])
        result = self.call("RT",edit(CASES["RT"][1],nblockx2=0),"--samples","3",code=4)
        self.assertEqual(result["stage"],"support")
        result = self.call("CellularDet",edit(CASES["CellularDet"][1],shock_dir=2),
                           "--samples-x1","2","--samples-x2","2",code=4)
        self.assertIsNone(result["data"])

if __name__ == "__main__":
    unittest.main()
