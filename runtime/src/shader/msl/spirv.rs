fn hdr(op: u32, wc: u32) -> u32 {
    (wc << 16) | op
}

fn encode_str(s: &str) -> Vec<u32> {
    let mut b = s.as_bytes().to_vec();
    b.push(0);
    while b.len() % 4 != 0 {
        b.push(0);
    }
    b.chunks(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

fn inst(op: u32, ops: &[u32]) -> Vec<u32> {
    let mut v = Vec::with_capacity(ops.len() + 1);
    v.push(hdr(op, 1 + ops.len() as u32));
    v.extend_from_slice(ops);
    v
}

// Storage classes.
const SC_UNIFORM_CONSTANT: u32 = 0;
const SC_INPUT: u32 = 1;
const SC_UNIFORM: u32 = 2;
const SC_OUTPUT: u32 = 3;
const SC_WORKGROUP: u32 = 4;
const SC_FUNCTION: u32 = 7;
const SC_STORAGE_BUFFER: u32 = 12;

// Decorations.
const DEC_BLOCK: u32 = 2;
const DEC_COL_MAJOR: u32 = 5;
const DEC_ARRAY_STRIDE: u32 = 6;
const DEC_MATRIX_STRIDE: u32 = 7;
const DEC_BUILTIN: u32 = 11;
const DEC_NO_PERSPECTIVE: u32 = 13;
const DEC_FLAT: u32 = 14;
const DEC_CENTROID: u32 = 16;
const DEC_SAMPLE: u32 = 17;
const DEC_LOCATION: u32 = 30;
const DEC_BINDING: u32 = 33;
const DEC_DESCRIPTOR_SET: u32 = 34;
const DEC_OFFSET: u32 = 35;

// Built-ins.
const BI_POSITION: u32 = 0;
const BI_POINT_SIZE: u32 = 1;
const BI_CLIP_DISTANCE: u32 = 3;
const BI_CULL_DISTANCE: u32 = 4;
const BI_PRIMITIVE_ID: u32 = 7;
const BI_FRAG_COORD: u32 = 15;
const BI_POINT_COORD: u32 = 16;
const BI_FRONT_FACING: u32 = 17;
const BI_SAMPLE_ID: u32 = 18;
const BI_SAMPLE_MASK: u32 = 20;
const BI_FRAG_DEPTH: u32 = 22;
const BI_NUM_WORKGROUPS: u32 = 24;
const BI_WORKGROUP_ID: u32 = 26;
const BI_LOCAL_INVOCATION_ID: u32 = 27;
const BI_GLOBAL_INVOCATION_ID: u32 = 28;
const BI_LOCAL_INVOCATION_INDEX: u32 = 29;
const BI_SUBGROUP_SIZE: u32 = 36;
const BI_NUM_SUBGROUPS: u32 = 38;
const BI_SUBGROUP_ID: u32 = 40;
const BI_SUBGROUP_LOCAL_INVOCATION_ID: u32 = 41;
const BI_VERTEX_INDEX: u32 = 42;
const BI_INSTANCE_INDEX: u32 = 43;
const BI_BASE_VERTEX: u32 = 4424;
const BI_BASE_INSTANCE: u32 = 4425;

// GLSL.std.450 instructions.
const GLSL_ROUND: u32 = 1;
const GLSL_FABS: u32 = 4;
const GLSL_SABS: u32 = 5;
const GLSL_FSIGN: u32 = 6;
const GLSL_SSIGN: u32 = 7;
const GLSL_FLOOR: u32 = 8;
const GLSL_CEIL: u32 = 9;
const GLSL_FRACT: u32 = 10;
const GLSL_RADIANS: u32 = 11;
const GLSL_DEGREES: u32 = 12;
const GLSL_SIN: u32 = 13;
const GLSL_COS: u32 = 14;
const GLSL_TAN: u32 = 15;
const GLSL_ASIN: u32 = 16;
const GLSL_ACOS: u32 = 17;
const GLSL_ATAN: u32 = 18;
const GLSL_ATAN2: u32 = 25;
const GLSL_POW: u32 = 26;
const GLSL_EXP: u32 = 27;
const GLSL_LOG: u32 = 28;
const GLSL_EXP2: u32 = 29;
const GLSL_LOG2: u32 = 30;
const GLSL_SQRT: u32 = 31;
const GLSL_INVERSE_SQRT: u32 = 32;
const GLSL_FMIN: u32 = 37;
const GLSL_UMIN: u32 = 38;
const GLSL_SMIN: u32 = 39;
const GLSL_FMAX: u32 = 40;
const GLSL_UMAX: u32 = 41;
const GLSL_SMAX: u32 = 42;
const GLSL_FCLAMP: u32 = 43;
const GLSL_UCLAMP: u32 = 44;
const GLSL_SCLAMP: u32 = 45;
const GLSL_FMIX: u32 = 46;
const GLSL_STEP: u32 = 48;
const GLSL_SMOOTH_STEP: u32 = 49;
const GLSL_FMA: u32 = 50;
const GLSL_DETERMINANT: u32 = 33;
const GLSL_MATRIX_INVERSE: u32 = 34;
const GLSL_LENGTH: u32 = 66;
const GLSL_DISTANCE: u32 = 67;
const GLSL_CROSS: u32 = 68;
const GLSL_NORMALIZE: u32 = 69;
const GLSL_FACE_FORWARD: u32 = 70;
const GLSL_REFLECT: u32 = 71;
const GLSL_REFRACT: u32 = 72;
const GLSL_FIND_ILSB: u32 = 73;
const GLSL_FIND_SMSB: u32 = 74;
const GLSL_FIND_UMSB: u32 = 75;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Layout {
    Std140,
    Std430,
}

#[derive(Clone, PartialEq, Eq, Hash)]
enum ConstKey {
    Bits(u64),
    Bool(bool),
    Null,
    Composite(Vec<u32>),
}

fn round_up(v: u32, a: u32) -> u32 {
    if a <= 1 {
        v
    } else {
        let v64 = v as u64;
        let a64 = a as u64;
        (((v64 + a64 - 1) / a64) * a64).min(u32::MAX as u64) as u32
    }
}

fn ty_size_align(ty: &Ty, structs: &[StructDef], l: Layout) -> Result<(u32, u32), String> {
    match ty {
        Ty::Bool => Ok((4, 4)),
        Ty::Int(w, _) => {
            let b = w / 8;
            Ok((b, b))
        }
        Ty::Float(w) => {
            let b = w / 8;
            Ok((b, b))
        }
        Ty::Vector(elem, n) => {
            let (s, _) = ty_size_align(elem, structs, l)?;
            let size = s
                .checked_mul(*n)
                .ok_or_else(|| "vector layout overflow".to_string())?;
            let align = if *n == 2 { 2 * s } else { 4 * s };
            Ok((size, align))
        }
        Ty::PackedVector(elem, n) => {
            let (s, a) = ty_size_align(elem, structs, l)?;
            let size = s
                .checked_mul(*n)
                .ok_or_else(|| "vector layout overflow".to_string())?;
            // Packed vectors are tightly packed: alignment is the scalar alignment.
            Ok((size, a))
        }
        Ty::Matrix(elem, cols, rows) => {
            let col = Ty::Vector(elem.clone(), *rows);
            let (csize, calign) = ty_size_align(&col, structs, l)?;
            let stride = match l {
                Layout::Std140 => round_up(csize, 16),
                Layout::Std430 => round_up(csize, calign),
            };
            let size = stride
                .checked_mul(*cols)
                .ok_or_else(|| "matrix layout overflow".to_string())?;
            Ok((size, calign))
        }
        Ty::PackedMatrix(elem, cols, rows) => {
            let col = Ty::PackedVector(elem.clone(), *rows);
            let (csize, calign) = ty_size_align(&col, structs, l)?;
            let stride = round_up(csize, calign.max(1));
            let size = stride
                .checked_mul(*cols)
                .ok_or_else(|| "matrix layout overflow".to_string())?;
            Ok((size, calign.max(1)))
        }
        Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
            let (esize, ealign) = ty_size_align(elem, structs, l)?;
            let stride = array_stride_for(esize, ealign, l);
            let size = stride
                .checked_mul(*n)
                .ok_or_else(|| "array layout overflow".to_string())?;
            let align = match l {
                Layout::Std140 => 16,
                Layout::Std430 => ealign,
            };
            Ok((size, align))
        }
        Ty::RuntimeArray(elem) | Ty::BufRuntimeArray(elem, _) => {
            let (_, ealign) = ty_size_align(elem, structs, l)?;
            let align = match l {
                Layout::Std140 => 16,
                Layout::Std430 => ealign,
            };
            Ok((0, align))
        }
        Ty::Struct(sid) => {
            let def = structs
                .get(*sid as usize)
                .ok_or_else(|| format!("internal: invalid struct id {sid}"))?;
            let mut offset = 0u32;
            let mut max_align = 1u32;
            for f in &def.fields {
                let (fs, fa) = ty_size_align(&f.ty, structs, l)?;
                offset = round_up(offset, fa);
                offset = offset.checked_add(fs).ok_or("struct layout overflow")?;
                max_align = max_align.max(fa);
            }
            let align = match l {
                Layout::Std140 => round_up(max_align, 16),
                Layout::Std430 => max_align,
            };
            Ok((round_up(offset, align.max(1)), align.max(1)))
        }
        other => Err(format!("type {other:?} is not valid in a shader buffer")),
    }
}

fn array_stride_for(esize: u32, ealign: u32, l: Layout) -> u32 {
    match l {
        Layout::Std140 => round_up(esize, 16),
        Layout::Std430 => round_up(esize, ealign),
    }
}

/// Returns the stride of a matrix reached through (possibly nested) arrays, if
/// the type contains a matrix.
fn matrix_stride_of(ty: &Ty, structs: &[StructDef], l: Layout) -> Result<Option<u32>, String> {
    match ty {
        Ty::Matrix(elem, _cols, rows) => {
            let col = Ty::Vector(elem.clone(), *rows);
            let (csize, calign) = ty_size_align(&col, structs, l)?;
            Ok(Some(match l {
                Layout::Std140 => round_up(csize, 16),
                Layout::Std430 => round_up(csize, calign),
            }))
        }
        Ty::Array(e, _) | Ty::BufArray(e, _, _) | Ty::RuntimeArray(e)
        | Ty::BufRuntimeArray(e, _) => matrix_stride_of(e, structs, l),
        _ => Ok(None),
    }
}

fn array_view(ty: &Ty) -> Option<(&Ty, Option<u32>)> {
    match ty {
        Ty::Array(e, n) | Ty::BufArray(e, n, _) => Some((e, Some(*n))),
        Ty::RuntimeArray(e) | Ty::BufRuntimeArray(e, _) => Some((e, None)),
        _ => None,
    }
}

// ---------------------------------------------------------------------------
